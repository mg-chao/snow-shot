# macOS screenshot support and validation

Snow Shot uses ScreenCaptureKit on macOS 15+, including when a migrated settings
file selects DXGI, WGC or GDI. Windows capture API and color-filter restoration
controls are hidden without changing their stored values. Screenshot selections
can be pinned through the shared export pipeline; screen recording remains
unavailable on macOS.

## Capture startup benchmark

Build the application and the `snow-shot-capture-startup-performance-benchmark` target with
`build-snow-shot-macos-arm64-performance`. Deploy the `SnowShot` install component before running
the benchmark. The benchmark host needs Screen Recording and permission to post keyboard events.
Use one active display and keep the desktop input idle while it runs.

```sh
cmake --build --preset build-snow-shot-macos-arm64-performance \
  --target snow_shot snow-shot-capture-startup-performance-benchmark
cmake --install build/snow-shot-macos-arm64-performance --component SnowShot \
  --prefix "$PWD/build/snow-shot-macos-arm64-performance/run"
build/snow-shot-macos-arm64-performance/snow_shot/snow-shot-capture-startup-performance-benchmark \
  --app "$PWD/build/snow-shot-macos-arm64-performance/run/snow_shot.app/Contents/MacOS/snow_shot" \
  --launches 24 --captures 4 > build/macos-capture-startup.jsonl
```

The benchmark uses an isolated settings profile and a dedicated global shortcut. It timestamps
the shortcut before posting the event and reads the WindowServer display timestamp of the first
frame with the overlay. Pixel probes check the newly captured desktop and the selection both
inside and outside its expected bounds. The fixture then changes color behind the overlay to
confirm that the visible image stays frozen until Escape closes it. A wrong or partial frame
fails the run. Use `--mode window` or `--mode disabled` to verify the other smart selection
settings and `--compare-app` to alternate two builds in ABBA order.

For multi-display first-frame acceptance, use two active extended displays and add
`--multi-display`, with `--captures` set to at least 2. The fixture gives each display a
distinct desktop and alternates the cursor between them, so each display acts as the
preferred overlay and as the deferred overlay. Both displays must show the correct first
frame, stay frozen and close on Escape. The JSON rows include each display's result.

The JSON Lines output records the first capture of each new process separately from repeat
captures. Memory rows report that process's resident bytes after startup and after the overlay
closes and settles. `--idle-ms` controls the latter interval.

## Workflows and sizing

Ordinary, delayed, fixed-region and smart selections share the editor, annotations,
OCR/QR, clipboard, image export, autosave and history pipeline. Direct capture
resolves the display under the pointer or an eligible window of the frontmost
application before dispatching work. Window captures preserve transparency.
Snow Shot samples the pointer before dispatch and requests clean pixels from
ScreenCaptureKit. The sampled hotspot also selects the current monitor. Editable
captures keep a small patch of final cursor pixels alongside the clean frame.
Exports can insert that patch as they read each row. Standalone images can blend
the cursor during acquisition. An unavailable cursor leaves the capture clean.

The macOS canvas uses desktop **points**, with the desktop's minimum origin
translated to (0, 0). Display adjacency, rotation, offsets and gaps are preserved.
The selection toolbar edits points and separately shows output pixel dimensions.
For a selection, the maximum backing scale of displays with positive-area
intersection determines the output size:

`ceil(selection width × scale)` by `ceil(selection height × scale)`.

Touching a display edge does not select its scale. Each source is smoothly
resampled through the same canvas transform; gaps remain transparent (formats
without alpha use the existing flattening policy). Annotations, rounded corners
and shadows are rendered at the output resolution. Exported pixel dimensions do
not depend on a Qt device-pixel-ratio tag.

Two adjacent, top-aligned 1920 × 1080-point displays at 2× and 1× therefore produce
**7680 × 2160 pixels**; each display occupies 3840 × 2160 pixels. Selecting only the
1× display produces 1920 × 1080 pixels. History format 2 stores complete source
canvas rectangles, coordinate space and backing scale independently of image
size. Version 1 records retain their original pixel semantics. Restored point
geometry does not depend on which monitors are currently attached.

Scrolling captures pass desktop points to native acquisition and a fixed pixel
viewport to the stitcher. Pause/resume and direction changes retain that viewport.
Display changes invalidate the session and present a recoverable error. Explicit
window exclusions remain active. Automatic scrolling sends events to the
application beneath the selection, excluding Snow Shot's own windows, without
moving the pointer. The isolated macOS input adapter resolves CoreGraphics'
`CGEventSetWindowLocation` bridge at runtime because PID-directed wheel events
do not populate AppKit's local position. This symbol is exported but not in the
public SDK; if unavailable on a future macOS release, automatic scrolling fails
recoverably instead of moving the pointer. Requalify it when upgrading macOS.

## Color handling

SDR screenshot buffers use sRGB. The application declares sRGB in the default Qt
surface format before creating `QApplication`, so Cocoa tags raster windows with
sRGB rather than the monitor's ICC profile. QPainter copies image samples without
color conversion; using a monitor profile for those sRGB samples introduces a color
cast. Tagged imported pins are converted to sRGB before composition.

Capture leases, selection exports and scrolling snapshots retain their sRGB tag.
The codec bridge declares the same color description for packed and streamed
encoding, and screenshot encoding retains it. PNG exports carry the standard sRGB
chunk; source EXIF and other imported metadata do not cross the row-source bridge.

Image imports carry the decoded frame's ICC profile or standard primaries and
transfer function through the versioned codec ABI. The Qt adapter attaches that
declaration while wrapping the owned RGBA/BGRA buffer, without copying the raster.
Clipboard images and file-pin batches use the same decoder. Profiles remain
attached to the original pixels until the compositor or encoder converts them to
sRGB. Untagged imports retain their existing interpretation.

Focused color regression checks:

```sh
ctest --test-dir build/snow-shot-macos-arm64-debug --output-on-failure \
  -R '^snow-shot-(raster-color-space|macos-raster-color-space|direct-capture-frame|selection-render|screenshot-export-service|scrolling-image-replay|image-codec-backend-smoke|clipboard-mime-data|file-pin-batch|macos-clipboard-roundtrip)-tests$'
```

The raster test runs offscreen, and its Cocoa variant checks hidden opaque,
translucent, tool and popup windows, including native surface recreation, without
requiring Screen Recording permission. Requalify the native profile checks when
upgrading Qt. On a profiled display, also check the live selection, a pin, saved
PNG and a pasted image against the source, including repeated capture of a pin.

## Permission recovery

Screen Recording permission is required for capture. Use the existing App
Permissions page to open System Settings, enable the deployed Snow Shot copy,
and relaunch when macOS requests it. Permission denial is reported without a
capture retry loop. A locked desktop or disconnected display is unavailable,
even when Screen Recording permission was previously granted.

Accessibility enables smart element selection and automatic scroll input. Without
it, smart selection keeps window fallback; the automatic-scroll action opens the
existing permission guidance. See the signing and stale Accessibility-grant
recovery instructions in `docs-macos-build.md`. Do not reset unrelated TCC grants.

## Targeted validation

Set up build tools using `source scripts/snow-build-environment.sh` followed by
`snow_setup_tools`. Build the app and the named test executables before running
these filtered checks (never the full suite):

```sh
ctest --test-dir build/snow-shot-macos-arm64-debug --output-on-failure \
  -R '^(snow-shot-(selection-render|screenshot-export-service|screenshot-history|capture-history-repository|direct-capture-native|direct-capture-workflow|direct-capture-frame|ocr-cpu-recognition-service|ocr-background|qr-recognition-service|capture-worker|physical-cursor|selection-geometry|capture-workflow|scrolling-image-replay|scrolling-auto-scroll|scrolling-capture-exclusion|selection-resize-workflow|screenshot-color-picker|settings-catalog|macos-shell-policy)-tests|snow-canvas-(filter-render|smart-erase)-tests)$'
cargo test --manifest-path snow-crates/Cargo.toml -p snow-capture -p snow-capture-c -p snow-macos --lib
cargo clippy --manifest-path snow-crates/Cargo.toml -p snow-capture -p snow-capture-c -p snow-macos --all-targets -- -D warnings
```

Selection fixtures exercise the required 7680 × 2160 result, seams, smooth
resampling, individual scales, partial/edge-only intersections, negative origins,
vertical offsets, portrait displays, transparent gaps, scale-only reconfiguration,
per-display cursor mapping, and legacy Windows output sizes. Export and history
fixtures check annotations, pixel dimensions, PNG data and disconnected sources.
Scrolling replay covers both directions, pause/resume, stale generations, and
changed pixel viewports. Native-frame tests cover validation and lease lifetime.

Run the interactive smoke check only on an unlocked desktop with existing grants:

```sh
cmake --build build/snow-shot-macos-arm64-debug --target snow-shot-macos-screenshot-native-smoke
ctest --test-dir build/snow-shot-macos-arm64-debug \
  -R '^snow-shot-macos-screenshot-native-smoke$' -V
```

It shows temporary fixture windows, captures the desktop and a translucent window
with both cursor modes, checks versioned geometry, cancellation and retained
leases, reads an excluded-window region stream, and round-trips PNG and clipboard
images. It restores clipboard formats after testing. If Accessibility is granted,
it also tests direct target resolution and horizontal/vertical scroll dispatch to
a helper process while checking that the pointer stays fixed. Missing native
prerequisites are reported explicitly, not treated as validated functionality.

## Background main-window protection

Visible captures invoked over another application temporarily order Snow Shot's main
window out before acquisition or presentation. Fully obscured windows are included;
hidden and minimized windows are not. Foreground self-capture remains supported.
The lease spans scrolling, return to editing, and recapture. Completion restores the
same surviving native window with `orderBack:`, independently of keyboard-focus
restoration. Explicit reopening supersedes the lease and pending focus restoration.

Focused checks:

```sh
cmake --build --preset build-snow-shot-macos-arm64-debug --target \
  snow_shot snow-shot-macos-screenshot-focus-tests \
  snow-shot-macos-screenshot-focus-native-tests snow-shot-capture-workflow-tests
ctest --preset test-snow-shot-macos-arm64-debug --output-on-failure \
  -R '^snow-shot-(macos-screenshot-focus(-controller)?|capture-workflow)-tests$'
ctest --test-dir build/snow-shot-macos-arm64-debug --output-on-failure \
  -R '^snow-shot-macos-capture-background-window-native-tests$' -j 1
```

The Cocoa regression starts a separate process and verifies that its native window
completely covers the main-window fixture in WindowServer order before capture.
It exercises process-activating Qt raises, scrolling input transparency, restoration,
explicit reopen/hide/close, minimization, destruction, and native-surface replacement.
It needs a desktop session but no Screen Recording or Accessibility permission.
The same regression was compiled against the original focus implementation and failed
at `capture activation must not reveal the obscured main window`; it passes with the
guard. `--without-background-guard` is a test-only negative control.

For hardware acceptance, leave Settings behind a browser and invoke both the ordinary
capture shortcut followed by the scrolling toolbar action and the direct scrolling
shortcut. Test manual/automatic scrolling, pause/resume, recapture, cancellation,
copy/save, and pinning. Start with a multi-region selection and verify that dragging a
viewport edge passes through to the browser. Move the fixed-size viewport along its axis,
then return to the editor and check that the original regions remain individually editable. Settings must remain absent during capture and return behind
the browser afterward. Repeat across displays and fullscreen Spaces, checking that
neither the active Space nor the main window's geometry/state changes. Also capture
Settings while Snow Shot is initially foreground, and explicitly reopen it from the
Dock/tray during capture.

## Hardware acceptance checklist

On a Retina + non-Retina pair, repeat ordinary/delayed/fixed and direct captures;
annotate across the shared edge, copy/paste, save PNG/JPEG, run OCR/QR, and restore
history after disconnecting a monitor. Confirm the exact sizing example above,
negative origins, portrait layouts and desktop gaps. Check cursor inclusion on
both displays. Scroll in each direction, pause/resume, and change a display scale
while scrolling; the session must stop with a recoverable error.

Take an ordinary screenshot to warm the capture session, then leave Snow Shot
in the background. Compare the first ordinary screenshot after display-only
sleep and after system sleep with a second capture immediately afterward. Try
the shortcut as soon as the desktop is usable. Repeat on the built-in display
and with an external display reconnecting through a dock. Both captures should
open a usable overlay on the current displays.

Development validation used one Apple Silicon Mac with a 3840 × 2160 capture
surface. Physical mixed-scale displays, live monitor reconfiguration, Intel
hardware and Windows runtime tests were unavailable. Rust cross-checks for
x86_64-apple-darwin and x86_64-pc-windows-msvc supplement the native ARM64 build;
they do not replace physical hardware acceptance.

The ARM64 app and affected targets built successfully. Validation passed 23
unique filtered CTest tests, the permission-enabled native screenshot smoke,
89 `snow-capture` tests (3 ignored), 40 `snow-capture-c` tests and 15 `snow-macos`
tests. The three capture crates passed Clippy with warnings denied. Translation
extraction found no unfinished entries in English, Simplified Chinese or
Traditional Chinese. OCR coverage includes a translated point canvas rendered
at 2×; QR fixtures cover large images. These checks do not constitute a manual
end-to-end qualification of every editor action.

The ancillary non-Windows updater build cleanup passed its service tests and
Clippy. Its transaction fixtures require a canonical temporary directory on
macOS (`TMPDIR=/private/tmp`); the default `/var` alias is intentionally rejected
by the updater's symlink protection.

## Recapture cursor ownership

Recapture excludes only its editing surfaces. Its cursor owner can be another
Snow Shot window or a foreign floating panel. Scrolling's normal-window and
foreign-process filters must not be reused for this selection.

The recapture transaction uses AppKit's native mouse hit test and steps below
explicitly excluded window IDs. WindowServer bounds alone are insufficient:
click-through windows and decorative system surfaces can cover the pointer
without receiving input. The selected native ID is used to resolve process
metadata, and the same hit test runs again before cursor refresh. Windows owned
by Snow Shot are activated through their retained `NSWindow`; external windows
use Accessibility. A local mouse refresh is dispatched to the verified window,
then its actual view handles a cursor update, including when the stationary
pointer remains inside an existing tracking area. Both Qt and native input
transparency last through capture and are restored when the transaction ends.

Run the focused checks with:

```sh
ctest --test-dir build/snow-shot-macos-arm64-debug \
  -R '^snow-shot-macos-(screenshot-window-target|recapture-(focus|native|floating|local|local-floating))-tests$' \
  --output-on-failure
```

The target-policy tests need no live desktop or permissions. Native cases cover
normal and floating cursor owners in both processes, a separate click-through
surface, repeated keyboard recapture, input/focus restoration, and actual captured
I-beam pixels. Native cases skip without Accessibility or Screen Recording access.

Validation on 2026-09-21: the Debug application build and all ten related
capture-worker, capture-workflow, target-policy, recapture, and overlay checks
passed. Repeated same-process native cases also passed five runs each. A temporary
binary using the old scrolling target policy failed both the foreign floating
and same-process regressions; the floating fixture explicitly verifies that its
WindowServer layer remains nonzero while inactive. Changed C++/Objective-C++
files passed clang-format, and `git diff --check` passed. No full suite was run;
clang-tidy is disabled in this build.
