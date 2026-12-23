# Reclaiming macOS window buffers

## Release policy

[RasterWindowPresentation](../src/platform/windowpresentation.cpp) observes the
overlay or floating toolbar from construction. On Cocoa it allows reuse only
when it sees a new hidden `QWindow` with an unsized backing store. These widgets
can prepare raster pixels while hidden, but never flush them before showing.

Widget show and hide events revoke eligibility. The helper also observes
`QWindow::visibleChanged` in case an event filter intercepts the widget event.
A weak reference tracks the Qt window itself, so a reused native address or a
second ID change cannot erase a previous show. Cancelling preparation, changing
screen or scale, and temporarily hiding a window never grant eligibility.

| Window at capture end | Action on Cocoa |
| --- | --- |
| Known unused window, no raster allocation | Keep the hidden window. |
| Prepared partly or fully without showing | Cancel queued work, resize to zero, then pair an empty paint with `endPaint` without flushing. Check the paint device before accepting reuse. |
| Shown, including a previous show followed by hidden preparation | Clear and commit the visible layer tree before the terminal hide. Destroy the native surface when its owner releases the buffers. |
| Unknown history, native publisher, unsupported surface, or failed discard | Destroy the native surface. |
| Evicted pool entry | Destroy immediately and cancel outstanding prewarm work. |

[Capture teardown](../src/presentation/overlay/screenshotoverlaycoordinator.cpp)
keeps the renderer available for deferred export. After cleanup, the
[overlay pool](../src/presentation/overlay/screenshotoverlaypool.cpp) creates new
slots synchronously. When a retained slot needs a new window, macOS queues
creation at low priority. A new capture can acquire it immediately, and
a pending reveal or eviction supersedes the queued request. Only creation
can wait. Cleanup releases the old frames and backing stores synchronously.

A hidden toolbar can keep its window while its owner survives. Destroying the
owner can also destroy its native children, so the toolbar restores transient
ownership when Qt recreates the window. The original-image preview and visible
toolbar use the same pre-hide compositor cleanup as overlays. The radial menu
keeps its gesture reuse interval. Windows retains its layered-window reset
and display-affinity guard.

### Why the distinction matters

In [Qt 6.12.0's Cocoa backend](https://github.com/qt/qtbase/blob/v6.12.0/src/plugins/platforms/cocoa/qcocoabackingstore.mm),
`resize` records a request. An empty `beginPaint` at size zero discards
the back buffer. Before the first flush this is the only buffer. After a
flush, Qt can also hold front and spare IOSurfaces. Neither a zero size nor
an empty paint device proves that those surfaces have been released.

In the initial experiment, a displayed 4K overlay retained 95.0 MiB of
resident IOSurfaces after resizing to zero and 63.3 MiB after an additional
empty paint. Native destruction left zero. Replacing the entire store
without destroying the window needed changes to Qt's private widget and
repaint-manager pointers. In 1 of 32 trials at 4K and 4 of 32 at 1080p it
also left an extra frame at 100 ms. The application and regression benchmark
use the [public backing-store API](https://doc.qt.io/qt-6/qbackingstore.html).

The [idle allocator trim](../src/runtime/memoryoptimizationcontroller.cpp)
is independent. It cannot reclaim live Qt or WindowServer frames.

## Measured effect

Apple M4, macOS 27.2.1, shared Qt 6.12.0 Cocoa, DPR 2, arm64 Release performance
preset. Each workload ran in four fresh processes. Timings are medians of 32
samples, excluding the first of nine cycles in each process. Footprint growth
is relative to the same process before its first cycle. Settled growth is the
median of the four process endpoints.

### Automatic window tracking

The verification run used the application's native widget sibling policy.
All 28 processes finished with zero resident IOSurface bytes and no owned
unmapped row in `vmmap`. The 252 cycles include warmups. For a displayed 4K
overlay the median close consumed 1.44 ms of GUI CPU and prewarming consumed
another 1.11 ms. The combined column uses the median of per-cycle sums.

| Window | Synchronous close (ms elapsed) | Close + prewarm (ms GUI CPU) | Footprint growth at 100 ms (MiB) | Settled growth (MiB) |
| --- | ---: | ---: | ---: | ---: |
| Unused 4K overlay | 0.05 | 0.05 | 0.09 | 0.12 |
| One preparation slice, 4K | 0.10 | 0.10 | 0.14 | 0.16 |
| Fully prepared 4K overlay | 0.52 | 0.52 | 0.16 | 0.19 |
| Displayed 1080p overlay | 2.22 | 2.88 | 2.36 | 2.50 |
| Displayed 4K overlay | 1.80 | 2.54 | 2.30 | 2.50 |
| 1242 × 142 point toolbar | 2.42 | 1.81 | 5.79 | 5.94 |
| 1600 × 900 original-image preview | 2.58 | 1.65 | 4.42 | 4.57 |

### Original paired comparison

The earlier experiment compared revision `2230dc114` with the first version
of the reuse policy, before automatic tracking. It reversed the process order
in rounds two and three. The partial preparation case was added after the
baseline. These measurements were collected separately from the verification
run above and cannot isolate the cost of the observer.

| Window | Synchronous close (ms elapsed) | Close + prewarm (ms GUI CPU) | Footprint growth at 100 ms (MiB) | Settled growth (MiB) |
| --- | ---: | ---: | ---: | ---: |
| Unused 4K overlay | 3.50 → 0.05 | 2.32 → 0.05 | 0.23 → 0.08 | 0.27 → 0.12 |
| One preparation slice, 4K | 0.09 | 0.09 | 0.09 | 0.15 |
| Fully prepared 4K overlay | 3.87 → 0.37 | 2.50 → 0.37 | 0.23 → 0.06 | 0.27 → 0.16 |
| Displayed 1080p overlay | 5.11 → 2.32 | 3.14 → 3.27 | 2.28 → 2.34 | 2.39 → 2.49 |
| Displayed 4K overlay | 3.03 → 1.53 | 2.52 → 2.52 | 2.12 → 2.28 | 2.34 → 2.44 |
| 1242 × 142 point toolbar | 2.50 → 2.16 | 1.86 → 1.85 | 8.23 → 5.73 | 5.65 → 5.86 |
| 1600 × 900 original-image preview | 2.47 → 2.73 | 2.13 → 1.84 | 9.59 → 4.34 | 4.24 → 4.46 |

All 52 final readings had zero resident IOSurface bytes and no owned unmapped
row. A 4K overlay with the extra top point uses about 31.7 MiB per buffer.

Cancelling before reveal saved work. For a displayed 4K overlay the improvement
was in responsiveness. Median synchronous close CPU fell from 2.52 to 1.40 ms,
with 1.13 ms of prewarming deferred. For tools, clearing before hide mainly
returned memory earlier. The preview took slightly longer to close in elapsed
time. The results describe one machine and do not set release deadlines.

## Reproduction

Use the native Release performance preset. Run one process at a time without
concurrent builds. The [benchmark](macos_window_reclamation_benchmark.mm)
uses isolated settings and synthetic windows. It never captures the desktop.
Run the block below four times to collect the verification sample count.
Reverse the workload order in rounds two and three.

The `prepared` and `overlay` fixtures require one complete page preparation
per cycle. If a screen or scale change interrupts preparation, the benchmark
exits with an error. Rerun that fixture once the display configuration is stable.

```sh
cmake --build --preset build-snow-shot-macos-arm64-performance \
  --target snow-shot-macos-window-reclamation-benchmark --parallel 4
bench=build/snow-shot-macos-arm64-performance/snow_shot/test-bin/snow-shot-macos-window-reclamation-benchmark
for fixture in unused partial prepared overlay; do
  "$bench" -platform cocoa --fixture "$fixture" --width 3840 --height 2160 --cycles 9
done
"$bench" -platform cocoa --fixture overlay --width 1920 --height 1080 --cycles 9
for fixture in preview toolbar; do
  "$bench" -platform cocoa --fixture "$fixture" --width 1600 --height 900 --cycles 9
done
```

Each JSON record includes GUI thread CPU, elapsed time, and Mach physical
footprint in bytes. `close` ends when the synchronous release and prewarm
request return. `prewarm` times delivery of the overlay's pending events
separately. Add the two values **per sample** to compare combined CPU costs.
`idle` follows a 100 ms wait. `settled` follows an additional 500 ms after
the last cycle. Inspect both the IOSurface and owned-unmapped rows of
`vmmap -summary` in the JSON. A zero resident IOSurface reading alone can
miss a frame charged through WindowServer.

Open includes hidden preparation for a displayed overlay and ends upon
observing the first native layer contents. The benchmark checks alternating
pixel colors on the overlay and preview, then repaints twice to exercise
multiple buffers. It checks a visible frame after cancellation measurements
and verifies that a toolbar published a surface. It excludes the extra
repaints, fixed waits, capture acquisition, export and actual on-screen
presentation latency from the timed intervals.
