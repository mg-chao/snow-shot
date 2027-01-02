# macOS media implementation and acceptance

This implementation targets macOS **15.0 or newer**, with separate arm64 and
x86_64 builds. It is an implementation in progress, **not completed acceptance of
the comprehensive macOS plan**. Snow Shot's Qt recording workflow now uses the
native session through the common recording C API; its SDR integration and
acceptance coverage are documented in
`../../snow_shot/tests/macos_recording_tests.md`. Remaining media requirements
are listed below rather than implied by a successful compilation.

## Ownership and architecture

- `snow-media`: tagged geometry, shared-edge projection, pixel/plane/color
  descriptions, rational clock domains, immutable CoreVideo leases, SDR/HDR
  conversion primitives. It does not depend on capture or recording.
- `snow-macos`: objc2 native ownership, ScreenCaptureKit, CoreAudio/AVAudioEngine,
  public input observation, CoreText, cursor sampling, and Metal-backed Core Image
  composition. No legacy screenshot acquisition API is used.
- `snow-capture`: the common capture facade and a macOS native extension.
  Snapshots use `SCScreenshotManager` sample buffers; continuous sources use
  persistent `SCStream` instances.
- `snow-recording-runtime::macos` handles live SDR recording.
  Native hardware recording submits NV12 surfaces to FFmpeg VideoToolbox.
- `snow-recording-export`: encoding, muxing, editable transcoding and export.
- `snow-capture-c`: capture-only static library, independently buildable without
  FFmpeg. `snow-recording-c`: recording/export static library. Windows C callers
  and the aggregate Rust FFI library use the separated recording symbols.

Common capture options select `BackendTuning::Default` or explicit settings in
`tuning::windows`. macOS rejects explicit Windows tuning. Common `WindowId`
values are tagged by platform; the recording API uses the same type. Window
IDs remain session-scoped. Windows GPU recording still uses the specialized
`snow-d3d11` interface;
a single shared native-surface interface for both platforms is outstanding.

## Capture contract

Use `snow_capture::native::{DesktopConfig, DesktopSession, DesktopEvent}` on
macOS. Targets include primary display, an enumerated display, an enumerated
session-scoped window, or a tagged desktop region. Primary display resolves once;
it never changes to another monitor when the original disappears.

Display enumeration, display and region preparation, and layout refresh use
Core Graphics. `CGGetActiveDisplayList` supplies the display IDs. Each mirror
set contributes its source display. The current mode's pixel-to-point ratios
applied to `CGDisplayBounds` preserve the oriented backing size, including on
rotated Retina displays. Display enumeration needs neither screen recording
permission nor a list of windows. Independent-window targets use ScreenCaptureKit
for their geometry.

After wake, `CGDisplayCopyDisplayMode` can keep returning null for an active
display. Only then does the reader request a snapshot of `NSScreen` sizes on
the main thread. It matches the display ID and oriented point dimensions,
uses `convertRectToBacking` for the pixel size, and keeps the Quartz origin.
All affected displays share that snapshot for one layout read. Workers wait
at most 250 ms so the GUI thread can join them during shutdown. Desktop
discovery and follow-mouse preparation also honor the remaining capture
deadline. Cancellation wakes the waiter and discards any late reply.
A timeout is reported separately from a missing or inconsistent display,
which invalidates the entire layout.

When investigating a failed screenshot after wake, use **Settings → Export &
storage → Data storage → Export logs → Copy**. The ZIP includes logs and crash
reports. Ask for the local time of the failed attempt. Find `display.wake`
and the next `macos.display_enumeration_failed` warning. Its `fields.reason`
distinguishes an empty active list, a missing or mirrored primary, a failed
mode lookup with no usable AppKit size (`mode_unavailable`), and invalid
display dimensions. The message records the generation and IDs from that read
when available. For `mode_unavailable`, `fallback` identifies why the reader
could not recover the backing size. In particular, `appkit_timeout` means
the main thread did not supply a snapshot within the wait budget.
Canceled reads produce no enumeration warning. Match
`display_id` to `display.configuration` in the same session for Qt's last
reported refresh rate. A mode lookup failure has no native rate to report.
The `count` in `capture.finished` counts captured frames, while `active_count`
in the warning counts the IDs returned by Core Graphics.

All monitor workers use one layout from a single Core Graphics generation.
Each worker reuses its display descriptor only while the display ID and the
reconfiguration generation still match. From the first reconfiguration
begin callback until the first completion, layout reads and reuse are
unavailable. A running stream can refresh its plan on the next poll. While
the source is interrupted, the recording worker allows up to 20 ms between
polls, bounded by the caller's timeout. Cancellation wakes it immediately.
Overdue video output slots do not shorten this retry interval.

For a native-size monitor snapshot, ScreenCaptureKit determines the backing
size from the filter. The worker compares the raw buffer with the planned
pixel dimensions before composition, including when exclusions are active.
Regions and explicit output sizes retain their requested scaling. The desktop
C API checks the supplied layout before dispatch and checks each frame's
geometry and the generation again before returning pixels. A mismatch reports
`SNOW_CAPTURE_ERROR_DISPLAY_CHANGE` so Qt can invalidate the layout revision
even when its screen-change notification has yet to arrive. Without a supplied
layout, the session refreshes stale workers once before dispatch, even if the
caller omitted the refresh flag. A further change during preparation or
capture rejects the request. Recapture checks each frame against the refreshed
worker layout and keeps the current image and selection on failure.

ScreenCaptureKit provides the filters for acquiring pixels. Ordinary captures
and `snow_capture::native::enumerate_windows()` request on-screen windows only.
Persistent window pins, explicit offscreen lookups and window or process
exclusions need the complete inventory. Exclusions must still apply if a hidden
window becomes visible during capture.

Explicit idle preparation queues an optional lookup for whole-display
screenshots without exclusions. A 16 ms delay lets an already queued shortcut
cancel this work before it starts. The dispatch queue checks permission without
prompting and only publishes filters within 150 ms of scheduling. No pixels or
window inventory are cached by idle work. A foreground request takes ready
filters immediately and does its own lookup if necessary. Only a successful
acquisition promotes an idle filter for reuse. Cold capture, layout refresh
and recovery do not start speculative work.

Before an ordinary window stream starts or restarts, and before a direct
window screenshot, the worker checks the window's owner, visibility and
bounds against the plan. A missing or changed probe requires fresh discovery.
Only an active stream can defer this check until the next inspection interval.
An independent-window screenshot can use its planning filter once.

All macOS desktop geometry is in **points**, with a top-left origin and downward
positive Y. Frame dimensions and destination rectangles are **pixels**. Regions
default to the highest intersecting display scale. Shared projected edges avoid
independent rounding seams. Desktop gaps are transparent for screenshots and
black for recording. Display/window output defaults to native pixel resolution.
Native window capture omits shadows.
`DesktopConfig::capabilities()` resolves the current target transform, source
count, native format, available CPU formats and exclusion support without starting
a stream or acquiring pixels. It shares validation with session startup and
requires screen permission on a worker thread. `CaptureSupport::current()` queries
OS, architecture and Metal support without requesting permission. Capability
snapshots are not target reservations. Display filters accept excluded window
IDs and process IDs. Independent-window capture rejects display exclusions.

`Configuration` precedes a frame in the new geometry generation. Composition
retains each source timestamp; several monitors are not an atomic acquisition.
Repeated output is explicitly marked duplicate. Suspended/blank/stopped samples
invalidate in-flight observations. The first terminal native error is sticky
and takes priority over a saturated notification queue.

Native queue depth is three. Callback delivery, conversion-worker input and
latest output are bounded. The copy worker moves native frames into a four-buffer
owned GPU pool. Retaining all leases applies backpressure and drops observations
instead of retaining unlimited ScreenCaptureKit buffers. Retained leases survive
session shutdown. CPU mapping is explicit, read-only, and respects row/plane
strides. A completed GPU render precedes lease publication.
`PixelBuffer::to_cpu_format` explicitly selects BGRA8, RGBA8 or floating-point
HDR without implicit tone mapping. The macOS-specific C interface serves live
window pins. It captures native-size SDR at 30 fps with a hidden cursor.
`snow_capture_macos_frame_pixel_buffer` borrows the native buffer without a CPU
readback. `snow_capture_macos_frame_map_rgba` caches one RGBA8 readback per
lease, shared by all retained frame handles.

SDR defaults to sRGB BGRA8, with RGBA8 CPU conversion available. Explicit HDR
capture uses ScreenCaptureKit canonical HDR on Apple Silicon and floating-point
CPU output. Intel reports HDR capture unsupported. Snow Shot records in SDR.

## Threading, permissions and errors

Run blocking capture, recording and C entry points on a **worker thread while
the host's main run loop runs**. Blocking capture APIs reject calls from the main
thread. `snow_macos::run_loop::drive_until` is supplied for command-line harnesses;
GUI applications should retain their normal event loop.

Permission checks do not prompt. Screen, microphone and input permission requests
are explicit. A host using microphone capture must supply
`NSMicrophoneUsageDescription`; the harness plist includes usage metadata.

Do not automatically retry permission errors. Targets that disappear are reported
unavailable. Public cursor sampling may withhold the system cursor shape; separate
cursor mode fails explicitly in that case. It never invents an arrow. Input
Monitoring and secure input are separately observed; interrupted input state is
cleared before accepting a new generation.

Each desktop dispatch owns its deadline, cancellation token and one lazy
ScreenCaptureKit lookup per window scope. Workers share a completed lookup
even when they start at different times. A successful whole-display filter
can survive across screenshots in the same layout. If ScreenCaptureKit rejects
it as inactive or unavailable, the worker replaces it once within the same
deadline. A failed screenshot releases the frame and leaves the worker usable
for the next request. Stream failures retain their own lifecycle.
Capture and audio configs carry a cloneable broadcast `CancellationToken`.
Cancel wakes all waiters; it invalidates late frame/audio delivery and cannot enter
an automatic retry loop. A pre-canceled operation performs no acquisition. C
capture/recording configs clone their cancellation handles, so releasing the C
handle after create returns is safe and does not cancel the session. Keep a handle
alive throughout a concurrent cancel call. A lost completion callback is a native
failure, distinct from cancellation or timeout.

Recording cancellation is checked during finalization and serialized with final
file publication. If publication wins that ordering, a subsequent cancel does not
undo the completed result. Native waits and stream teardown have timeouts and late
callbacks retain their own state. System-audio enumeration and stream-start waits
share one cancelable deadline. Full end-to-end deadlines for synchronous Metal work and every
multi-source stream operation, plus a single serialized native control queue,
remain incomplete. Hosts must not yet treat timeout values as strict real-time
upper bounds for every call.

## Recording and export

Snow Shot records SDR with H.264 or HEVC. The app and the recording harness
use the same 8-bit x265 build. Recording and clip export accept SDR sources.
HDR snapshot capture remains available independently.

For native MP4 recording, the worker composites SDR in sRGB BGRA and uses
`snow_macos::compositor::Nv12Writer` to convert each changed frame on Metal.
Full-size recordings without overlays skip the blend and still use this conversion.
The output is limited-range BT.709 NV12 with sRGB transfer and left-sited chroma.
The horizontal filter weights adjacent columns 1, 2, 1 around each even column,
replicating the left edge. It averages the two rows vertically. Software and
offline MP4 conversion of sRGB recordings use the same filter and color tags.

Native `StreamingEncoder` input uses `.native_input(PixelFormat::Nv12)` with
the result of `Nv12Writer::convert`. The live pool holds up to five surfaces.
For native input, live output uses VideoToolbox's speed versus quality hint.
Buffered compression presets can hold all five surfaces while waiting for
future frames. CPU input and offline exports retain full preset selection.
On `MacError::Timeout`, poll the encoder and retry the latest image without
committing a frame. Buffered offline encoding can retain more surfaces than the
pool allows, so the builder rejects native offline input. Use `.srgb_input()`
and RGBA pixels for offline SDR. This still supports VideoToolbox encoding.
For animation intermediates, pass the logical canvas and the builder's coded
dimensions to `Nv12Writer::new`. Metal extends the visible edges before chroma
filtering. When the native surface path cannot open, the CPU path converts
packed pixels and extends edges in a single copy. It tries VideoToolbox for
the selected codec before a hardware-preferred session uses software.

`NativeRecordingSession` writes the requested media file. `NativeRecordingReport`
contains the encoder report and counts of configuration changes, interruptions
and CPU readbacks. Source resize preserves the configured
even output dimensions and aspect ratio against black. Default cursor mode
is ScreenCaptureKit embedded.

Only one ScreenCaptureKit system-audio source is started. System audio
means desktop playback, independent of a selected video window, excluding the
recording process. At startup a missing preferred microphone may fall back to
the system default once. After startup an input opened by UID stays bound to
that UID during recovery. A stream opened on the default follows changes to
the default. Device changes reset conversion state and produce a
source-restarted event. Audio workers honor broadcast cancellation while
paused and when native packets complete late.

Only discovery enumerates devices and reads display names. It omits inactive
or unreadable endpoints. Starting a microphone resolves its UID or the system
default directly and checks the selected input's streams and availability.
Periodic checks read the bound device's liveness and, for a default stream,
the current default device ID.

Microphone startup uses the selected device's hardware input rate and channel
count for a planar Float32 tap. AVAudioEngine setup and cleanup run behind an
Objective-C exception boundary, including in Rust `panic=abort` builds. Hosts
can register `snow_recording_macos_set_microphone_diagnostic_callback` to retain
native exception names/reasons, operation, device ID and input/output formats
before optional-source handling reduces the failure to an unavailable status.
Snow Shot records these as `microphone.native_failed` in its diagnostic logs.

Direct recording supports click, trail and keyboard tiles composed through
Metal without capture-pixel readback. Hardware-only mode fails if the encoder
is unavailable. Hardware-preferred mode can fall back to software. Software
encoding, animated export and editable transcoding use CPU conversion or
readback.

`ClipSource::open` reads finalized media for trimming and export. With
post-processing enabled, the live recorder captures a high-quality MP4 with
effects already applied. The clip exporter draws the progress bar or timer
at the final output resolution and frame rate. A failed or canceled export
leaves the MP4 available until the user discards it.

## Standalone build

Run commands from the repository root. Xcode command-line tools and Rust 1.97.1
are required. Qt and OCR are not required for these standalone targets.

```sh
scripts/bootstrap-macos-media.sh arm64
export FFMPEG_DIR="$PWD/.tools/macos-media/installed/arm64-osx-snow-media/arm64-osx-snow-media"
scripts/build-macos-media.sh arm64 --recording
```

For Intel, provision `x86_64` and select the
`installed/x64-osx-snow-media/x64-osx-snow-media` profile, then build with
`scripts/build-macos-media.sh x86_64 --recording`. Each architecture has a separate
vcpkg install root; provisioning one must not prune the other. The provisioning
script pins vcpkg and verifies downloaded pkgconf/NASM archives. FFmpeg enables
VideoToolbox, H.264/HEVC, audio, GIF/APNG/WebP and the existing export containers.

Capture only:

```sh
scripts/build-macos-media.sh arm64
cmake -S snow-crates/native -B build/macos-media/capture -DCMAKE_BUILD_TYPE=Release
cmake --build build/macos-media/capture --target snow_capture_c_smoke
```

Add `-DSNOW_MEDIA_BUILD_RECORDING=ON` for the recording C target with the matching
`FFMPEG_DIR` and pkg-config on PATH. CMake selects the target architecture and
macOS 15 deployment target. It does not run Windows shader/DLL steps on macOS.
A universal binary must combine **two separately built** architecture outputs.

The build creates `SnowMediaHarness.app` and, with recording enabled,
`SnowRecordingHarness.app` under `build/macos-media/<rust-target>/`. The recording
app contains its provisioned dylib dependency closure and a relative runtime
search path; it is ad-hoc signed for local testing, not notarized for distribution.

```sh
build/macos-media/aarch64-apple-darwin/SnowMediaHarness.app/Contents/MacOS/SnowMediaHarness status
build/macos-media/aarch64-apple-darwin/SnowMediaHarness.app/Contents/MacOS/SnowMediaHarness list
build/macos-media/aarch64-apple-darwin/SnowMediaHarness.app/Contents/MacOS/SnowMediaHarness snapshot hdr
build/macos-media/aarch64-apple-darwin/SnowMediaHarness.app/Contents/MacOS/SnowMediaHarness stream
build/macos-media/aarch64-apple-darwin/SnowMediaHarness.app/Contents/MacOS/SnowMediaHarness benchmark
build/macos-media/aarch64-apple-darwin/SnowRecordingHarness.app/Contents/MacOS/SnowRecordingHarness /tmp/native.mp4 hevc system-audio pause
```

Explicit permission commands are `request-screen`, `request-input`, and
`request-microphone`. `inputs` enumerates microphones; `microphone [UID]` runs a
three-second sample/host-timeline check without requiring a display. `input`
counts passive events for three seconds without logging keys or mouse locations.
The recording harness accepts `software` or `preferred` to select an encoding
policy; its default is hardware-only. Do not run several capture acceptance harnesses at once.
Export with a progress bar using
`macos_export INPUT.mp4 OUTPUT [hevc|h264|gif|apng|webp] [FPS]` from the
Rust examples directory. FPS defaults to 30. Set `DYLD_LIBRARY_PATH="$FFMPEG_DIR/lib"` when running
that unbundled executable.

### Desktop screenshot benchmark

With Screen Recording permission, run the following from the repository root
on Apple silicon. Use the x64 preset and `x86_64-apple-darwin` on Intel.

```sh
scripts/build.sh snow-shot-macos-arm64-performance --target snow-shot-desktop-session-performance-benchmark
build/snow-shot-macos-arm64-performance/cargo/aarch64-apple-darwin/release/examples/desktop_session_benchmark
```

The benchmark rotates four scenarios over 24 trials each. It reports session
setup, first capture and repeat capture separately in CSV. Compare `idle_cold`
and `idle` for the effect of explicit preparation after the same 200 ms pause.
Compare `cold` and `immediate` for capture without a pause. Include setup time
when evaluating work on the critical path. The timed capture covers the desktop
C API through layout validation. The benchmark also checks every returned
BGRA buffer outside the timed interval. It saves no images. For
shortcut-to-overlay timings and pixel checks, see the
[Qt startup benchmark](../../snow_shot/tests/macos_screenshots.md#capture-startup-benchmark).

## Historical validation record (2026-09-16)

These results predate the removal of HDR video processing, the original
editable recording API and the version 2 bundle reader.

Only affected crate tests and filtered CTest targets were run. No full workspace
or repository suite was run.

- arm64 production FFmpeg and release capture/recording harnesses build; app
  dependency closure passes code-signature verification.
- Both production FFmpeg architecture profiles and both architecture release
  library/harness builds complete. Physical Intel execution was not tested.
- Windows capture, capture-C and audio all-target cross-checks passed; Windows runtime/Qt/performance
  acceptance remains outstanding.
- Native synthetic Metal/VideoToolbox SDR H.264 and HDR HEVC round-trips passed,
  including retained-pool ownership and effect-tile pixel orientation.
- Native editable HDR resize/transcode passed for HEVC Main10 with BT.2020/PQ
  metadata, tone-mapped H.264 and GIF. HDR fidelity on a calibrated HDR display is
  not established by these metadata tests.
- Related media, capture, audio, model, recording, export and C ABI tests pass;
  added tests cover cancellation broadcast/commit ordering, late audio, C token
  lifetime, capability validation, concurrent CPU mapping, required audio sources
  and PCM gap metadata. Both filtered C ABI smoke tests pass;
  the native GPU tests are explicit/ignored in unattended runs.
- Prior native acquisition checks observed SDR/HDR 1920×1080 snapshots and a
  five-second SDR stream, with a retained frame surviving shutdown. Prior direct
  SDR/HDR-plus-system-audio samples recorded 89 frames and zero reported CPU
  readbacks.
- A previous capture attempt reported no shareable displays. On September 16,
  the refreshed harness enumerated a single 1920×1080 display. Screen, microphone
  and input permissions were authorized. The passive input tap ran for three
  seconds with Active status and zero drops; no events occurred during that
  interval. No microphone device was enumerated, so microphone samples remain
  untested on this host.

September 16 continuation checks (Mac16,10, arm64, macOS 27.0):

- Affected library tests: `snow-macos` 15, `snow-media` 15, C recording 24,
  model 7, export 75 (one ignored), runtime 95. All nine explicitly selected native/software
  integration tests passed, including padded P010, retimed cursor pixels,
  HEVC/H.264/GIF exports, and CPU/Metal opaque/translucent colors.
- The destination BT.2020 YCbCr attachment is now set before Metal rendering.
  The regression test previously observed a 12-code red-luma error on first pool
  use; opaque/translucent color channels now agree within five 10-bit codes.
- Native 1920×1080 floating-point HDR snapshot acquisition passed. Direct and
  editable HDR/system-audio recordings with pause/resume encoded 70 frames each,
  with zero reported CPU readbacks and no reported interruptions. The editable
  session included separate cursor and input-effect assets; HEVC HDR and H.264
  SDR exports completed. After the color fix, a final packaged editable HDR run
  encoded 71 frames, zero readbacks and zero interruptions; HEVC export completed.
  This does not verify audible playback or manual input-effect appearance.
- Both architecture release libraries and signed harnesses build. The packager
  refreshes the entire provisioned dylib closure on every invocation; two
  deterministic tests cover dependency refresh and missing dependencies.
- Clippy passed with and without optional timing/experimental conversion hooks.
  Intel macOS all-target checks and Windows capture/audio/model checks passed.
  Both filtered C ABI tests passed.
- License collection completed: 183 notices, 98 Rust packages, 5 vcpkg packages.

### Historical single-display measurements

On an Apple M4 with one 1920×1080 display, separate 16-sample Release runs
observed desktop-session setup p50 of 43.9 ms before lazy composition, 34.2 ms
after it, and 26.3 ms after visible-window planning. A separate 30-snapshot run
observed warm one-shot p50 of 66.2 ms before visible-window acquisition and
56.0 ms after it. The four-to-five-second stream probes remained near 57–58 fps
with no reported drops; these short, uncontrolled runs are diagnostic, not
sustained throughput or cross-machine acceptance thresholds.

| Capture operation | Result |
| --- | --- |
| 30 snapshots | Cold 132.7 ms; warm p50 59.5 ms, p95 61.6 ms, p99 62.6 ms |
| 1080p stream, 5 seconds | 56.0 frames/s; source age p50 2.6 ms, p95 7.8 ms; 2 drops |
| 4K stream, 5 seconds | 56.5 frames/s; source age p50 4.9 ms, p95 11.1 ms; 1 drop |

These capture paths performed no CPU mapping. Stream source age measures callback
to consumer delay, not full capture-to-display latency. Software HEVC HDR at
1280×720 encoded 88 frames with 88 reported readbacks in the initial three-second
run. After live-encoder tuning, a short run encoded 84 frames with 84 readbacks;
peak RSS fell from 702 MiB to 275 MiB (process footprint 771 MiB to 345 MiB).
Scene content and brief concurrent synthetic-test activity were uncontrolled;
these are diagnostic observations, not sustained throughput/regression acceptance.
CPU/GPU utilization, full allocation/readback stage timing, long-term memory,
physical Intel/macOS 15, multi-display and Windows comparisons remain outstanding.

New logs under `build/macos-media/` include `sept16-final-tests.log`,
`sept16-native-tests.log`, `sept16-color-agreement.log`, `sept16-clippy.log`,
`sept16-timing-clippy.log`, `sept16-clippy-final.log`, `sept16-intel-check.log`,
`sept16-windows-check.log`, `sept16-capture-benchmark.log`,
`sept16-software-hdr-native.log`, `sept16-software-hdr-tuned.log`, and
`sept16-native-editable-export.log`.

Current continuation logs are under `build/macos-media/`: `continuation-tests.log`,
`audio-cancellation-tests.log`, `cpu-mapping-tests.log`,
`continuation-native-tests.log`, `continuation-windows-check.log`,
`continuation-arm64-release.log`, and `continuation-intel-release.log`.

Relevant commands:

```sh
cargo test --manifest-path snow-crates/Cargo.toml -p snow-media
cargo test --manifest-path snow-crates/Cargo.toml -p snow-macos
# Set FFMPEG_DIR and DYLD_LIBRARY_PATH for recording tests.
cargo test --manifest-path snow-crates/Cargo.toml -p snow-recording-export --lib
cargo test --manifest-path snow-crates/Cargo.toml -p snow-recording-runtime --lib
cargo test --manifest-path snow-crates/Cargo.toml -p snow-recording-c --lib
cargo test --manifest-path snow-crates/Cargo.toml -p snow-recording-export --test macos_native -- --ignored --test-threads=1
ctest --test-dir build/macos-media/cmake-native -R '^(snow-capture-c|snow-recording-c)-macos-abi$' --output-on-failure
```

## Outstanding acceptance and implementation

1. Complete the common cross-platform API/native-surface migration, including
   unified display identity/geometry throughout shared callers and full
   per-target/OS/hardware/format capability queries.
2. Complete serialized native control and strict end-to-end startup/reconfigure/
   stop/cancel deadlines. Associate window geometry with the exact frame, and
   validate all sleep/wake, lock, display removal, and permission-revocation paths.
3. Evaluate GPU composition for clip export.
   Validate prolonged cursor/input-asset recording, real input interruptions,
   and CPU/Metal agreement across more displays, formats and effect overlaps.
4. Validate audio device reconfiguration, pause/resume, drift, overflow silence
   and interruption reporting over long recordings, including interruptions at
   stream termination before another timestamped packet arrives.
5. Measure acquisition, queue delay, conversion, composition, allocation,
   readback and retained resources independently with optional timing compiled
   out. Run prolonged start/stop and resource-retention tests.
6. Run physical Apple Silicon and Intel/macOS 15 acceptance, mixed Retina and
   rotated/negative-origin display setups, hotplug, system/microphone audio,
   input effects and cursor availability. Verify HDR content and playback.
7. Record optimized latency percentiles, throughput, CPU/GPU utilization, memory,
   allocations, readbacks and drops for snapshots, small regions, 1080p/4K,
   multi-display composition and direct recording. Compare against Windows
   pre-refactor behavior and performance on Windows hardware.

## Licensing

The macOS FFmpeg profile includes GPL x264/x265. The existing license collector
supports `-StandaloneMedia` without requiring Qt and collects Cargo and vcpkg
notices. Upstream objc2-family license sources are retained under `licenses/cargo`.
Redistribution must include the generated notices and the applicable source/license
obligations; local harness signing does not change the libraries' licenses.

## Capture exclusion through common APIs

The common `CaptureOptions` now carries owned `excluded_windows` and
`excluded_processes` arrays. macOS propagates them to every display source of
snapshots and continuous sessions, including region composition and stream
recreation. Lists are bounded to 4096 entries and normalized; direct window
capture rejects display exclusions before native acquisition. The common C
interfaces use `SnowCaptureExclusions`, copy input arrays during creation, and
carry the same filters through direct recording. Stream config version 2 and
the current recording config include this structure. Recompile C callers after
layout changes.

Use `SNOW_CAPTURE_DIRECT_RECORDING_CONFIG_VERSION` and the matching structure size.
Call `snow_recording_enumerate_microphones` on a worker to list active input IDs
and display names. Copy both strings during the callback. Set
`microphone_device_id_utf8` to the preferred ID or leave it null for the system
default. Pass the same preference to `snow_recording_audio_monitor_create`.
If the preferred input is unavailable at startup, the audio worker tries the
default once. Permission denial and cancellation stop acquisition. The worker
keeps the resolved selector for recovery, and the next recording tries the saved
preference again.

On both Windows and macOS, obtain `snow_recording_session_cancellation`
before calling `snow_recording_session_start`. A concurrent discard calls
`snow_recording_cancellation_cancel` on that independent handle. The start
worker owns the session exclusively. Release the handle with
`snow_recording_cancellation_destroy` after the cancel callback has retired.

The `system_audio_gain_db` and `microphone_gain_db` fields accept integer gains
from -24 to 24 dB. Gain is applied before mixing or separate-track encoding.
Live controls use `snow_recording_session_set_audio_gain`. Opt-in metering uses
`snow_recording_session_set_audio_metering` and
`snow_recording_session_take_audio_levels` to read post-gain peaks and source status.

`microphone_noise_reduction` accepts a `SnowRecordingMicrophoneNoiseReduction`
value. Snow Shot defaults to Low. The mixer filters only active microphone samples
after gain and metering, before mixing or writing separate MP4 or M4A tracks.
It uses one 10 ms block of lookahead and keeps the original timestamps and
endpoint. Disabled bypasses the filter. Idle monitoring never runs it.

The recording start option in MCP accepts `microphone_noise_reduction` with the
values `disabled`, `low`, `medium` and `high`. Omitting the option uses the saved
preference. An override applies to that recording only. While recording,
`options.microphone_noise_reduction` in the recording state reports the level
chosen at Start, or `disabled` when the session has no microphone input.

The recording runtime uses `RecordingAudioConfig` for source selection, controls,
48 kHz stereo PCM and track layout. Each source has its own timeline. Capture
intervals, sequence gaps and discontinuity flags identify breaks in packet order.
A track also starts a new segment after dropping overlapping or late samples.
Queued PCM from before a break keeps its original processing history. Duplicated
mono runs one model until the first differing stereo block, which forks that
history into independent channel states.

Recording can update exclusions without restarting video capture.
`snow_recording_session_request_exclusions` copies the new IDs and required popup
IDs and returns a generation immediately. Content discovery runs on a separate
worker, retries until required windows are available, and initiates asynchronous
updates for every active ScreenCaptureKit filter. Snow Shot polls
`snow_recording_session_exclusion_status` and delays new surfaces covered by a
pending update. On failure it warns once per recording and lets the affected
controls open. A rejected expansion cannot release an earlier pending surface.
Successful native acknowledgments invalidate both queued frame stages and cached
desktop images. While paused, the same update configures the next stream startup.
An acknowledgment timeout reports failure but retains unfinished native callbacks.
New filter mutations and display handoffs wait until those callbacks settle.
After failure, handoffs and reopens use the last fully applied filter. Replacement
and resumed streams check their own content snapshot for the required IDs from
that filter that are still in the latest accepted window list. This lets a
destroyed popup disappear even if its removal failed. An addition becomes
required only after its filter succeeds. A callback from a stream retired during
pause cannot approve a replacement group.

Audio previews use `snow_recording_audio_monitor_create`, which returns before
native acquisition. Cancel immediately with `snow_recording_audio_monitor_cancel`,
then destroy on a worker with `snow_recording_audio_monitor_destroy`. Destruction
joins the owner worker and releases its native audio engine before returning;
recording startup waits for this retirement to prevent overlapping acquisition.

Qt resolves NSView handles to NSWindow window numbers on the GUI thread. It passes
successful exclusion IDs into recording and scrolling configs before workers
start, preserves them across scrolling direction changes/export pauses, and
restores original sharing policies on cleanup. Explicit ScreenCaptureKit filters
are required: NSWindow sharing policy is not a system-wide exclusion guarantee.
Native pixel acceptance and related commands are documented in
`../../snow_shot/tests/window_capture_exclusion_tests.md`.
