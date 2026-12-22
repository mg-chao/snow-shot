# Memory optimization benchmarks

These examples run deterministic workloads through production APIs. Run each
scenario in its own process. For the current stitching reference benchmark, run
the following from `snow-crates/`.

```sh
cargo run --release --locked --no-default-features -p snow-stitch-images \
  --features perf-instrumentation --example memory_reference_benchmark -- \
  stitch-reference-vertical 31
```

The reference scenarios alternate positions inside a completed canvas. Each
push checks the position and confirms the canvas stayed unchanged. The final
comparison covers every output byte outside the timed section.

| Scenario | Expected work per measured push |
| --- | --- |
| `stitch-reference-vertical`, `stitch-reference-horizontal` | Match consecutive captures without reading a canvas window |
| `stitch-fallback-vertical`, `stitch-fallback-horizontal` | Alternate brightness by 16 levels to force one canvas window read |

Append `-4k` to any scenario to exercise a 31.6 MiB viewport. The
`pixel-registration` scope measures the pixel checks on each reference.
`preparation` counts only materialized canvas windows. Reusing a cached
window costs zero preparations. Scopes are inclusive and can overlap.

## Historical memory optimization comparison

Compare `5aff3a15` (the merged main branch before memory optimization)
against `8c90efb6`. The intermediate `865805a0` already uses
page-backed raster storage; comparing against it measures only the later copy
reductions. Do not label that comparison as the complete branch improvement.
The lockfiles differ by the added local `snow-memory` crate and references to it;
all registry/Git package identities and checksums should match. Use each revision's
locked file and record both hashes rather than substituting a mismatched lockfile.

Use the fixtures from `8c90efb6` for both historical builds. Copy
`snow-crates/benchmark-support/memory.rs` and the four example sources named
below from that revision into the same paths in `5aff3a15`. These four examples
need no manifest changes. Build both checkouts with the same Rust toolchain,
release profile, third-party dependencies, features, and environment.

```sh
cd snow-crates
cargo build --release --locked --no-default-features \
  -p snow-capture --example memory_buffer_benchmark \
  -p snow-stitch-images --example memory_paths_benchmark --example memory_snapshot_benchmark \
  -p snow-ocr-process --example memory_transfer_benchmark \
  --features snow-ocr-process/dynamic-onnx-runtime
```

Use an explicit, separate `CARGO_TARGET_DIR` for each revision; executables are
then in its `release/examples/` directory. Invoke each executable with `SCENARIO SAMPLES`.
The default is 31 samples with three warmups before measurement. Debug builds are
rejected.

| Executable | Scenario | Timed work per sample |
| --- | --- | --- |
| `memory_buffer_benchmark` | `capture-reuse` | Reuse and overwrite one 3840 × 2160 RGBA capture buffer |
| `memory_buffer_benchmark` | `capture-resize` | Shrink by 64 rows, overwrite, regrow within capacity, overwrite |
| `memory_buffer_benchmark` | `capture-cow` | Clone one 4K frame and write a byte, preserving the original |
| `memory_buffer_benchmark` | `capture-import` | Copy packed 4K pixels to Vec and import through `Frame::from_rgba8` |
| `memory_buffer_benchmark` | `capture-churn` | Release and recreate eight fully written 4K buffers |
| `memory_paths_benchmark` | `stitch-repaint` | Replace the last 128 rows of a 3840 × 21600 canvas eight times |
| `memory_paths_benchmark` | `stitch-retained` | Same replacements while retaining eight immutable snapshots |
| `memory_paths_benchmark` | `stitch-horizontal` | Replace 128 columns of a 21600 × 1920 canvas eight times |
| `memory_paths_benchmark` | `stitch-export` | Export an unaligned long snapshot in batches of 64 rows |
| `memory_paths_benchmark` | `stitch-materialize` | Materialize all pixels of the long vertical canvas |
| `memory_paths_benchmark` | `stitch-orb` | Estimate a 64-pixel upward content shift at 1920 × 1080 |
| `memory_snapshot_benchmark` | `stitch-small-snapshot` | Create and drop an unaligned 128-row snapshot; separately retain it after dropping the canvas |
| `memory_transfer_benchmark` | `ocr-transfer` | Validate a real 4K shared-memory slot and convert its RGBA pixels to BGR |

Output is JSON Lines. Sample records contain `scenario`, dimensions, zero-based
`iteration`, `elapsed_ns`, `checksum`, and `logical_bytes`. Phase records report
`empty`, `setup`, `live`, and `drop` with the following metrics:

- `rss_bytes`: current process resident memory on macOS and Linux, or null on
  other platforms. These checkpoints include mappings and allocator retention.
- `heap_live_bytes`, `heap_peak_bytes`: live and peak requested System allocator
  bytes. OS page mappings are excluded. The peak resets after warmups, before
  samples, and includes the live setup payload.
- `heap_allocated_bytes`, `heap_allocations`: total requested System allocator
  traffic during the measured samples. Reallocation counts as one allocation.
- `logical_bytes`: intended live image payload, excluding capacity headroom,
  temporary outputs, spare tiles, row staging, and metadata. The tiny snapshot adds a
  `snapshot-retained` checkpoint before materializing its validation output.

The live checkpoint precedes printing sample records. The drop checkpoint follows
release of every payload owned by the workload. Warmups deliberately condition the
allocator, so drop RSS measures retention after sustained work. Collect process
peak RSS externally as well: a live checkpoint can miss transient allocation
peaks. Heap traffic alone cannot establish a space reduction when storage moves
from the heap to OS mappings. Counting allocator atomics are enabled equally on
both revisions and add a small amount of overhead to allocation-heavy operations.

Checksums sample each 4096th byte and the last byte. Workloads additionally assert
dimensions, sentinel pixels, clone isolation, and motion detection. Compare exact
paired checksums before interpreting timing changes. The ORB fixture uses four-pixel
texture blocks; equally precise offsets can tie within two pixels of -64, so its
checksum also includes the actual offset, keypoint counts, and match count.

The tests cover CPU buffer ownership, tile reuse, snapshot leases, canvas
materialization, motion estimation, and OCR staging. Native screen capture,
ONNX inference, hardware encoding, FFmpeg export, and recording overlay
compositing require separate platform fixtures.

The materialize workload replaces a retained previous result. Its transient peak
includes the canvas, old result, and new result, and its timing includes destruction
of the old result. This models repeated result replacement; it does not measure
the minimum memory for a single export.

### Complete historical comparison including copy reductions

Also copy `snow-capture/examples/memory_overwrite_benchmark.rs` and
`snow-stitch-images/examples/memory_reference_benchmark.rs` from the
`snow-crates/crates/` directory of `8c90efb6` into `5aff3a15`. Both revisions
require `record_decisions: true` for `Stitcher::push` to return a decision.
The fixture from `8c90efb6` enables this option and clears the history after
setup and after each iteration. The current fixture assumes the newer API.

Add this entry to `snow-crates/crates/snow-stitch-images/Cargo.toml` in
`5aff3a15` only.

```toml
[[example]]
name = "memory_reference_benchmark"
required-features = ["perf-instrumentation"]
```

Run the following from `snow-crates/` in each historical checkout.

```sh
CARGO_TARGET_DIR=/absolute/path/to/output cargo build --release --locked -j4 \
  --no-default-features \
  -p snow-capture --example memory_buffer_benchmark --example memory_overwrite_benchmark \
  -p snow-stitch-images --example memory_paths_benchmark \
    --example memory_snapshot_benchmark --example memory_reference_benchmark \
  -p snow-ocr-process --example memory_transfer_benchmark \
  --features snow-stitch-images/perf-instrumentation,snow-ocr-process/dynamic-onnx-runtime
```

Save the example hashes, any fixture and manifest patches, build commands,
compiler version, deployment target, lockfile hashes, and binary hashes with
the results. Keep the production source at its exact revision.
On macOS use the same `MACOSX_DEPLOYMENT_TARGET=15.0` for both builds and the same
`RAYON_NUM_THREADS=4` when running the paired processes. Run the preserving capture
mode as a control alongside the overwrite mode.

Prefer separate target directories for comparison checkouts. When sharing a target
directory, freeze each version's executables and force the changed packages to
rebuild with scoped `cargo clean --release -p <package>` when switching checkouts;
do not rely on source timestamps alone. Confirm the capture metadata says
`compatibility_fallback: true` before and `false` after the overwrite fix.

| Executable | Arguments | Measured operation |
| --- | --- | --- |
| `memory_overwrite_benchmark` | `overwrite 20` | Clone a shared 4K frame, prepare a complete replacement, and copy all source bytes; the earlier API uses preserving preparation through a compatibility trait |
| `memory_overwrite_benchmark` | `preserve 20` | Same full replacement through the preserving API, as an unchanged control |
| `memory_reference_benchmark` | `stitch-reference-vertical 20` or `stitch-reference-horizontal 20` | Clone incoming input and call real `Stitcher::push` while moving within a bounded canvas; separately report inclusive production scopes |

The reference fixture verifies the complete final canvas outside timing and checks
motion decisions/keypoint diagnostics in every sample. Scope times overlap and
must not be added together.

## Stitching corpus equivalence and latency

`corpus_benchmark` runs the incremental stitcher on PNG sequences in the input
directory and its direct child directories. Root PNGs form their own sequence,
even when child directories exist. Only PNG files are included; deeper directories
are not scanned. Filenames are sorted lexically. Output and baseline directories
are excluded from discovery after resolving directory aliases, so both may live
inside the input directory. Input, output, and baseline must be distinct directories;
group names must produce distinct output filenames (case-insensitive on Windows
and macOS). Invalid directory roles or ambiguous names fail before artifacts are written.
Decode happens once per sequence, then immutable shared frame leases model the
production capture handoff. One warmup precedes the requested measured runs.
Push and final materialization timings are separate; decoding, output encoding,
and validation are excluded. Production stage scopes are inclusive.

Build the same example and feature set against both revisions, preserving the
baseline executable before changing production sources. On Windows, use the
`windows-msvc-performance` build environment and its Cargo target directory.

```sh
cargo build --release --locked -p snow-stitch-images \
  --features perf-instrumentation --example corpus_benchmark
corpus_benchmark INPUT BASELINE_OUTPUT 3
corpus_benchmark INPUT OPTIMIZED_OUTPUT 3 BASELINE_OUTPUT
```

Each output directory contains stitched PNGs and `results.json` with complete
decisions, geometry, full-pixel checksums, and timing samples. When baseline
output is supplied, every run must reproduce the complete motion decisions;
the first measured run also compares every decoded final pixel. Any difference
fails the process. This verifies exact equivalence to the baseline, not absolute
stitching accuracy or the correctness of movements already rejected by it.

Corpus report schema 4 and `scroll_4_benchmark` schema 5 record the
reference used for each decision and the canvas band actually repainted.
Regenerate older baselines before comparing traces.
`FastMatch` records verification before feature extraction and
`Registered` records verification after pixel and feature proposals compete.
Both report the measured overlap. Only feature scoring records candidate scores.
The CSV separates `scored_feature_candidates` from `overlap_blocks`.

### Replay order and reversals

Use replay mode to measure a change that can legitimately move decisions
between stages. The strict equivalence mode above remains available.

```sh
corpus_benchmark --replay all INPUT OUTPUT
```

- `straight` feeds each sequence forward and backward with fresh stitchers.
- `alternating` starts at zero-based index `len / 2`, moves up first and changes
  direction at every new endpoint. Five inputs give indices
  `2 1 2 3 2 1 0 1 2 3 4`. Every intermediate frame goes through `push`.
- `pairs` isolates the estimator on each adjacent pair in both directions.
  Both reference inputs are the same raw frame. This excludes the stitcher's
  choice of viewport or composed reference and all earlier decisions.
- `all` runs all three modes. The alternating walk takes `len * (len - 1) / 2`
  pushes after initialization. Only one sequence is decoded at a time.

Each CSV row covers one step after initialization, including duplicates and
rejections. `revisit` depends only on the input index having appeared earlier.
`reference` identifies the comparison that produced the decision.
`Viewport` uses the previous capture, including for duplicate checks.
`CanvasWindow` uses committed pixels, which can be the seed capture.
`Raw` identifies isolated pairs. A true `reversed` means the opposite view
supplied a proposal that passed forward verification.
The `ns` column measures the push or isolated estimate. The companion text
file records output width, height and an FNV-1a checksum of the final pixels.

Console counts describe accepted fast matches before placement checks.
Compare signed offsets, viewport positions and growth with known source
positions separately. After a rejection, measure displacement from the last
committed position. Compare first visits and revisits separately, retaining
all steps in their denominators. For timing, warm up both binaries and repeat
under the same thread settings. Join on sequence, order and step to compare
previously correct fast matches even if the new decision used a different stage.
