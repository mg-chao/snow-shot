# Capture exclusion

Snow Shot keeps capture controls visible while omitting them from captured display
or region pixels when window exclusion is supported and requested. The scrolling
overlay and toolbar follow the scrolling UI capture setting. The recording toolbar
follows the recording toolbar setting.

On Windows versions before Windows 10 2004 (build 19041), both settings are
hidden in the main settings, recording preferences and scrolling toolbar. Snow
Shot skips native exclusion, failure logging and the first-use scrolling prompt.
Saved preferences and prompt acknowledgment stay intact. Verify that changing
the preference through sync leaves an active scrolling capture running.
Run the supported and `snow-shot-unsupported-*` cases in separate processes so
the settings registry, presentation and capture code share one capability value.
Section reset must preserve hidden preferences. The native Windows implementation
checks the actual build independently of the test profile.

Window exclusion is best effort. Supported Windows versions try display affinity
before showing each surface and retry with composition when eligible. If exclusion
fails, the controls remain usable and may appear in the recording or screenshot.
Recording warns once per session, including startup failures for the toolbar,
auto-hide control or moving frame. The frame is excluded independently of the
toolbar preference.

For Windows builds 19041 through 26099 the composition fallback handles
`ERROR_NOT_ENOUGH_MEMORY` on eligible translucent surfaces. A moving frame without
child controls derives its native mask directly from the four painted strips.
The follow viewport tests compare every mask pixel at 100–200% DPI. Visible child
controls and editing require the full raster alpha mask. The Release follow
benchmark measures both paths against the same 1080p and 4K frames.

The recording toolbar's scoped guard covers tooltips, drawing groups, style
editors, color pickers and audio gain controls, including nested popovers. It
retains native identities across hide and show transitions. On macOS, a new
surface waits while its filter update is pending. A rejected or failed update
releases only identities without an earlier pending update. Layout does not
automatically retry a failed filter. An open parent keeps its native ID and can
stay visible while a child waits, even after a failed exclusion. If Qt replaces
a native window during `show()`, the new ID must pass the guard again.
Each submission includes all live excluded windows.
Removals reconcile against the last submitted filter and acknowledged IDs.
Obsolete completions cannot authorize a replacement or reopen a cancelled popup.

The application tooltip reuses one native window per recording guard. Dismissing
the tooltip must leave its ID available when a paused stream resumes with the
same filter. A tooltip in another window must use a separate surface so it does
not inherit the recording exclusion. Ending the guard releases the window and
cancels any tooltip still waiting for approval.

Windows uses `WDA_EXCLUDEFROMCAPTURE`. macOS 15+ saves the actual NSWindow sharing
policy and temporarily sets it to `NSWindowSharingNone`; **ScreenCaptureKit content
filters enforce omission in Snow Shot's captures**. Changing an NSWindow sharing
policy alone does not guarantee omission from third-party ScreenCaptureKit apps.
Restoration preserves the original policy, including a pre-existing `None` policy.
The native state retains the original NSWindow until restoration and is also
cleaned up when the owning QWidget is destroyed. Qt window access is GUI-thread
only; offscreen Qt platforms return unavailable without interpreting fake handles.

The shared `SnowCaptureExclusions` C structure is accepted by desktop, monitor,
region and continuous stream creation, and direct recording. Arrays are copied
before creation returns, sorted and deduplicated, with a 4096-entry limit per
input array. Empty lists may have null pointers. These IDs are macOS WindowServer
IDs and process IDs, never NSView pointers. Streams retain their exclusion
snapshot through pauses and native stream recreation. Direct recording also
supports asynchronous updates through `snow_recording_session_request_exclusions`.
The request copies IDs and returns a generation immediately. On macOS, a worker
enumerates all windows and verifies every required ID before updating all active
ScreenCaptureKit filters. `snow_recording_session_exclusion_status` reports the
requested/applied generations and pending or failed status. Updates while paused
configure filters for the next stream startup. Successful updates discard queued
frames and cached desktop images from the previous filters. After failure, a
display change uses the last successful filter once all callbacks have settled.
Replacement streams only wait for required IDs that remain in the latest
accepted window list, so a failed removal cannot block resume on a destroyed popup.
Independent-window capture rejects nonempty filters. Windows continues to use display affinity.
The macOS lists do not implement filtering for Windows backends.

Stream configuration version is 2. Use `SNOW_CAPTURE_DIRECT_RECORDING_CONFIG_VERSION`
and the matching structure size for direct recording. Version 30 includes
`microphone_noise_reduction`. Set it explicitly when checking gain, as Snow Shot
defaults to Low and zero-initialized C configurations disable the filter.
`system_audio_gain_db` and `microphone_gain_db` accept values from -24 to 24 dB.
Recompile callers when the structure layout changes.

Build and run the relevant checks:

```sh
scripts/build.sh snow-shot-macos-arm64-performance --target snow-shot-window-capture-exclusion-tests
scripts/build.sh snow-shot-macos-arm64-performance --target snow-shot-macos-window-capture-exclusion-tests
scripts/build.sh snow-shot-macos-arm64-performance --target snow-shot-screen-recording-controller-tests
scripts/build.sh snow-shot-macos-arm64-performance --target snow-shot-scrolling-capture-exclusion-tests
ctest --preset test-snow-shot-macos-arm64-performance \
  -R '^snow-shot-(window-capture-exclusion|screen-recording-controller|recording-capture-exclusion|scrolling-capture-exclusion)-tests$' --output-on-failure
# Native policy tests need a Cocoa desktop. Pixel tests additionally need existing
# Screen Recording permission; they return 77 when permission is unavailable.
ctest --test-dir build/snow-shot-macos-arm64-performance \
  -R '^snow-shot-macos-(window-capture-exclusion(-pixels)?|recording-capture-exclusion)-tests$' --output-on-failure
```

The offscreen tests verify independent failures, visibility, successful-ID
selection, duplicate exclusion, reverse-order restoration and destructor cleanup.
The recording fixture supplies stable window IDs for startup and replaces the
moving frame's ID to verify the next live filter on every host.
The Cocoa test verifies native identity, repeated exclusion, policy restoration
and QWidget destruction. Its pixel mode checks a colored overlay above a known
background through generic region snapshot and continuous stream C APIs, and
verifies capture visibility returns after restoration. The recording controller
test verifies the toolbar preference reaches the C configuration and native
sharing is restored after failure, stop and controller destruction. It also
exercises the platform-independent popup acknowledgment state and real nested
popup lifecycles with delayed/failed updates, superseded generations, rejected
requests, native replacement, removal and cancellation. The Stop tooltip test
checks its first delayed appearance, reuse across pause and resume without a
new filter request, and release after stop. It uses a simulated recording
session with real WindowServer IDs on Cocoa and synthetic IDs offscreen.

The scrolling pipeline test exercises actual asynchronous source creation,
mode replacement, export pause/resume, failed replacement and destruction with every combination
of successful and failed window exclusions. It checks each C stream configuration
and verifies streams are joined before restoration. Run the native tests on
both Apple Silicon and Intel and on macOS 15 before platform-wide qualification;
one machine does not qualify other OS versions or mixed-display configurations.

## Native audio gain qualification

Run on Windows with DXGI and WGC, and on macOS 15+ with ScreenCaptureKit. Use a
constant-level source, enable system audio and microphone, and inspect the exported
MP4 as well as the live UI. Disable noise reduction to isolate gain. Repeat with
mixed audio and separate audio tracks.

- Repeat with Low, Medium and High for MP4 and M4A. Speak at normal and quiet
  levels over a steady fan and intermittent typing. Compare the post-gain meter
  and the exported microphone track. Verify that the speaker track is unchanged.
  Pause, resume, reconnect the microphone and stop during a syllable. Check for
  missing audio, clicks at boundaries and a shifted endpoint.

- In ready, recording and paused states, hover each enabled audio button. Gain
  starts at 0 dB in the middle; −12/+12 dB lowers/raises the processed peak and the
  exported audio. The thumb stays at the gain position while the track follows
  audio. Check Reset, arrow/Page/Home/End keys, drag beyond the popover, clipping,
  Escape without stopping recording, outside click and application deactivation.
  An idle audio-off source permits gain editing with a zero meter. A source not
  captured by the active session stays disabled. GIF/WebP expose no gain popover.
- With **Capture toolbar in recording** on, the toolbar and visible gain popover
  appear in captured pixels. With it off, both stay usable on screen and are
  absent from every exported frame. Open/close and alternate sources repeatedly;
  no old meter value, native window flash or hidden preview should persist.
- Move the toolbar between monitors with different scales, then disconnect and
  reconnect its monitor while the popover is open. Topology changes close the
  popover before Qt moves native windows. Reopening must exclude the replacement
  HWND/NSWindow before showing it; the first exported frame must remain clean.
- Pause with each source enabled, change its gain and open its meter, then resume.
  The paused meter continues to respond, no audio is added to the paused export,
  and resumed audio uses the new gain. Any paused exclusion update must also apply
  to streams created on resume or after a capture-source topology change.
- Using a debugger or instrumented native build, defer exclusion completion,
  close/reopen the popover, replace its native ID, and deliver an old completion.
  A macOS acknowledgment for an older generation or different IDs must not expose
  the current surface. While hidden, no audio meter timer or preview is active.
- Fail Windows display affinity, or on macOS fail enumeration of a required
  hidden window and fail one of several ScreenCaptureKit filter updates. The
  popover opens and remains usable. Check that repeated failures show only one
  warning per recording. Remove the fault and reopen to verify retry. Updated filters
  must discard queued/cached frames from their previous exclusion snapshot.
- Stop, fail startup, close during pending exclusion, and destroy the controller
  with a popover open. No late acknowledgment reopens it, no preview capture or
  polling survives, and original native capture-sharing policies are restored.
  Start another recording to verify gain persistence and fresh exclusion state.
