# macOS global mouse validation

## Input routing

With bindings configured, only the six button transitions reach the gesture worker while it
waits for a match. The worker prepares two more session event taps for pointer and keyboard
events and keeps them disabled. A single run loop processes input, with a separate source for
configuration, permission updates and shutdown. Pausing gestures and clearing all bindings both
remove the listeners once outstanding input is settled.

On an exact match the worker enables and verifies both additional taps before suppressing the
press. An activation failure leaves the original click intact. Quartz inserts each tap at the
head of the chain, so the button tap must be created after the pointer tap. This lets the press
arm tracking in time for the first drag. The worker samples held buttons after installation to
account for releases during setup.

The button tap records physical transitions even while tracking. The pointer tap processes
those transitions in order with motion on one Mach port. If a release disarms tracking while
another press is in flight, the worker still knows which buttons the foreground app holds.
When the pointer tap is lost, the button tap cancels the gesture and consumes any release that
matches a claimed press.

Recovery records which taps lost delivery before repairing them. A healthy pointer tap still
consumes a queued mouse-up even if the keyboard tap times out and the session already shows
the button released. The same rule protects a queued Escape release during mouse recovery.
If a tap cannot be re-enabled, the worker replaces it on retry and samples session input after
restoring delivery. This clears ownership of releases missed during the outage and preserves
ownership of keys and buttons that are still down.

The initiating release fixes the endpoint. The last release owned by Snow Shot disables pointer
tracking before the callback returns. Any pointer event already in flight passes through with
its original flags. The keyboard tap can remain enabled to handle Escape, pair its release and
protect held activation keys while the UI opens. If Escape was already down before the gesture,
its repeats and release belong to the foreground app. A Settings preview keeps Qt's original
drag and release.

An error while disarming a filter still delivers the gesture's Finish or Cancel. The worker
keeps healthy taps needed to balance outstanding input. It requests one permission refresh
after a failure, and can retry installation on an unchanged grant or a binding edit. A persistent
failure leaves the listener unavailable until the next external update.

## Focused tests

The offscreen macOS fixture uses private Quartz events and an injected native API. It needs no
system tap, posted input or permissions. It covers all 75 button and modifier combinations,
ordinary input bypass, modifier masking, auxiliary buttons through number 31, previews, tap
failures, missed releases, permission changes, session loss and restart. It also interleaves
mouse and Escape releases with timeouts and retries, simulates repeated failures and verifies
that 1,000 active motion events make no permission queries, input samples or tap-control calls.
The shared tests cover matching, action delivery, capture buffering, pacing and stale callbacks.

Build Snow Shot and the affected tests using the macOS debug preset. On Apple silicon, run
the following focused selection.

```sh
ctest --test-dir build/snow-shot-macos-arm64-debug --output-on-failure \
  -R '^snow-shot-(global-mouse|macos-global-mouse|global-mouse-release|global-mouse-page|global-mouse-sync|app-permissions|radial-menu|selection-geometry)-tests$'
```

The opt-in Cocoa test uses real Quartz taps. Keep the mouse idle during this test and the
native benchmark. Both require Input Monitoring, Accessibility and permission to post events.
Missing access returns code 77 without prompting. The smoke test has the `interactive` and
`macos` labels and is excluded from default test presets.

```sh
ctest --test-dir build/snow-shot-macos-arm64-debug --output-on-failure \
  -R '^snow-shot-global-mouse-native-smoke-tests$'
```

The test checks production startup, then installs a controlled receiver before starting a
worker with test instrumentation. The receiver consumes tagged test traffic at the current
cursor position. The test filters pass unrelated input through unchanged. The test inspects
Quartz's enabled masks and posts a burst of press, drag, release, scroll and Escape without
waiting for a UI acknowledgement. It verifies ordered Begin, Update, Finish and Cancel events,
preserved scroll flags, and zero pointer callbacks for new motion, drags and scrolling after
release.

Production gestures accept matching session input from hardware, accessibility software, mouse
utilities and remote-control tools. The posting PID and event-source state describe provenance.
macOS Input Monitoring and Accessibility permissions control access to the session input stream.

## Performance checks

Build both benchmarks with the Release performance preset. Run them separately on the same
idle machine. Replace `arm64` with `x64` on Intel Macs.

```sh
perf=build/snow-shot-macos-arm64-performance
cmake --build "$perf" --target snow-shot-macos-global-mouse-benchmark snow-shot-global-mouse-benchmark
"$perf/snow_shot/snow-shot-macos-global-mouse-benchmark"
QT_QPA_PLATFORM=offscreen "$perf/snow_shot/test-bin/snow-shot-global-mouse-benchmark"
```

The native benchmark compares one binding with the empty list used for paused and unbound
gestures. Each group measures 250 tagged moves, unrelated drag updates or scrolls after warmup.
The drag's down and up are outside the measured interval. Check that the configured mask is
`600001e` (button transitions) and the unbound mask is `0`. Each group should have zero
gesture callbacks. Compare worker wakeups, worker CPU time, and median and p95 microseconds
from posting to delivery at the receiver. Other activity on the Mac can affect these timings.

The native `claimed` group times 80 matching Command–left drags after warmup. It reports the
time from posting the press, first drag and release to the worker's Begin, Update and Finish
callbacks. The receiver also checks that each claimed drag reaches it as an ordinary move
without Command. The `enable_call` and `disable_call` groups measure the Quartz calls within
those gestures, including keyboard cleanup after acknowledgement. A separate 1,000-update
drag targets 1,000 updates per second and reports the achieved rate, worker CPU time, wakeups
and delivery latency. UI acknowledgement and tap-mask checks run outside the timed intervals.

The shared offscreen benchmark drives 1,000 updates per second through the manager and capture
UI using a test backend. Compare the age of the latest input at paint completion and the
interval between paints. These benchmarks measure session delivery and UI scheduling separately.
Hardware cursor responsiveness requires a device check.

## Hardware checks

Launch Snow Shot with Cocoa, open Global mouse settings and grant Input Monitoring and
Accessibility through the permission action. If macOS requests a relaunch, follow the prompt.
Check that the banner becomes ready and revoked access clears the registered appearance of
configured bindings.

Compare free movement, ordinary drags and scrolling with gestures paused, unbound and configured.
Keep other capture features idle. Try a high-polling-rate mouse if available. After a Shift
gesture, keep Shift held and immediately scroll and click in another app. Check that the app
receives Shift even if the capture is still opening. Repeat with Escape and with a second mouse
button held through the initiating release.

Exercise both sides of Command, Control, Option and Shift with each available mouse button.
Check exact matching, excluded apps, Escape autorepeat, shortcut suppression and a quick Settings
preview. Repeat through a mouse utility and a remote-control session where available. Drag across
Retina and non-Retina displays, including displays left of or above the primary display. Check
the screenshot endpoint and radial menu selection on release. Repeat after disconnecting a
display, locking and unlocking, sleep, permission revocation and restoration, and app restart.
Interruptions should cancel pending work once and leave foreground keys and buttons balanced.
