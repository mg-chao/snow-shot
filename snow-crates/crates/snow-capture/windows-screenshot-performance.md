# Windows first-screenshot performance

Baseline revision `dc9b8ac67`. The trials use the Windows x64 MSVC Release workspace profile in `build/windows-msvc-performance/cargo`. The test machine has Windows 11 build 26300, a Ryzen 9 5950X, and a Radeon RX 6750 XT with driver 32.0.21045.29003. The primary display runs at 3840 × 2160 and 144 Hz. The power plan is Balanced.

## Capture entry points

- The interactive screenshot shortcut reaches `ScreenshotCaptureWorkflow::startCapture`, then `ScreenshotCaptureCoordinator` and `ScreenshotCaptureWorker`. On Windows the worker requests BGRA8, obtains the native display layout for initial capture, calls `snow_capture_desktop_session_capture_with_layout`, and hands frame leases to Qt. The C ABI sends one request per monitor to retained monitor workers. Each calls `CaptureSession::capture_snapshot_with_deadline`. Ordinary region selection crops the acquired desktop pixels.
- Direct focused-window capture uses `captureDirectTarget` and `snow_capture_target_screenshot`. It opens a window session under the same snapshot policy. Direct single-monitor capture identifies the requested monitor before opening its snapshot session. Full desktop history also acquires the desktop snapshot. Focused-window Auto uses WGC, DXGI, then GDI. Explicit desktop API settings remain preferences with fallback.
- The desktop screenshot setting Auto maps to `DisplayAuto`. A confirmed HDR desktop prefers WGC and SDR prefers GDI. The fallback order comes from `AutoBackendPolicy::prefer`. The native selector revalidates the display generation, remembers successful choices while the generation remains valid, and permits fallback only on eligible errors.
- The Rust rectangle snapshot builds a monitor intersection plan, writes per-monitor regions into the destination, and falls back to cropping a complete monitor frame when native region capture is unavailable. Snow Shot scrolling capture separately opens a continuous native region stream through `snow_capture_stream_create_region`, with WGC complete-surface Auto first. The one-shot region probe isolates the screenshot path.
- WGC creates a monitor or window capture item, opens a free-threaded frame pool and session, waits for a complete frame, then stages and converts the pixels. DXGI opens Desktop Duplication on the target output, rejects pointer-only first updates, and stages the output or native crop, including the visible desktop area for a DXGI window. GDI uses a monitor DC and `BitBlt` into a 32-bit DIB. Region capture blits the requested coordinates. GDI window capture starts with its window DC and falls back to `PrintWindow` before converting the pixels. Windows color correction, HDR output, and first-frame deadlines are part of the path.
- Application prewarming prepares monitor workers and the selected backend without leaving active pixel acquisition. Startup prewarming does not run for a direct window request. The prewarmed window and rectangle trials measure what the shared Rust snapshot API can prepare.

## Measurement

The existing Release `screenshot_benchmark` provides a primary-monitor stage breakdown in RGBA8, including the first capture and a separate repeated `capture_once` series. The existing `desktop_session_benchmark` exercises FFI preparation, snapshots, reset, and idle memory. Both historical raw benchmark formats are kept alongside the study measurements in the local build directory.

The controlled runner creates a stationary 1188 × 672 borderless four-color window and samples it, a centered 960 × 540 subrectangle, or the desktop through the initial-capture FFI. Each trial launches a new Release process with an explicit process-local `HIGHDPIAWARE` compatibility setting to match physical pixels at the host's 150% Windows scaling. A cold sample times setup and the request through returned pixels. A prewarmed sample times the same request on its prepared session after a 60 ms idle pause, with preparation duration and memory measured separately. The fixture checks image dimensions, the four reference colors, opaque alpha at those points, and that a usable frame returned. The probes request BGRA8 with screen-color restoration, consistent with the normal screenshot setting. Cursor composition is disabled for the controlled fixture. Window and rectangle use the Rust snapshot API to share the prewarming comparison.

Acceptance uses matched, interleaved binaries and reproducible P50 or P95 improvement, with failure counts, selected backend, image validity, parked working set and private memory, peak working set and commit, and prewarming costs examined together. Percentiles use nearest rank over usable captures. Failed attempts are counted separately. Memory is for the capture process and excludes dedicated GPU residency and other processes. [Windows process memory counters](https://learn.microsoft.com/en-us/windows/win32/api/psapi/ns-psapi-process_memory_counters_ex)

## Rounds

### 1. Subscribe before the first display enumeration

The existing Release examples showed approximately 24 ms to build the capture system and approximately 24–49 ms to prepare a single native target. The full fresh-process baseline had 0 failures in 960 attempts. Auto selected WGC across this fixture. Desktop cold P50/P95 were 226.2/243.1 ms for Auto, 227.7/235.5 ms for WGC, 118.3/124.2 ms for DXGI, and 87.8/96.5 ms for GDI. Prewarmed values were 176.9/185.4, 176.8/191.8, 93.1/100.9, and 62.5/67.9 ms respectively.

Starting the hidden display listener before discovery removes the second display enumeration on a stable desktop. All 47 targeted display-cache tests passed. The first comparison exposed path-specific Windows compatibility settings. The baseline executables had an on-machine `HIGHDPIAWARE` override. The candidate executables were DPI-virtualized, which produced invalid dimensions and invalidated the first comparison. The repeat applies the same process-local setting to all variants and checks primary output against the fixture's physical display size.

The corrected comparison passed all 396 candidate requests. Paired cold desktop median differences were −5.5 ms WGC, −5.3 ms DXGI, and −2.9 ms GDI. Prewarming became 2.5–3.7 ms faster across desktop backends. Working set and commit stayed within 0.5 MiB. Prepared GDI desktop had a slower P95 in this sample, so the final matrix will retest that tail. Retained pending the final comparison. The next experiment targets the WGC startup barrier.

### 2. Configure the WGC update mode before starting capture

The worker initially configured ReportOnly, started native capture, and then drained its frame pool while setting the requested update mode. Moving the mode selection before StartCapture keeps the initial complete frame available. Ordered mode still waits for a complete baseline. The targeted WGC unit filter passed 10 cases, with two interactive cases filtered by their ignore annotations. In the corrected 132 matched pairs, all frames passed. Cold desktop WGC went from 222.3/232.0 to 219.5/227.9 ms at P50/P95. Paired cold medians improved 2.2–3.3 ms across targets, while prepared medians and memory were close to baseline. Retained pending the final comparison. Next evaluate native pool depth and readback synchronization, which remain active on every first WGC frame.

### 3. Reduce the WGC pool from three buffers to two

The pool is created before the first frame. Two buffers returned all 64 frames, with no clear working-set or commit improvement. Cold region P50 improved from 225.1 to 215.5 ms but desktop P50 increased from 223.8 to 226.2 ms. The candidate had several large tail samples. The targeted WGC filter passed 49 cases. The smaller pool did not establish a reproducible improvement, so it stays out of the retained build. Next probe whether a one-buffer pool changes the tradeoff.

### 4. Use a single WGC pool buffer for snapshots

A one-buffer pool returned all 56 frames. Paired median latency improved by 5.9–9.3 ms across the four trial cells, but cold desktop's largest sample was 511 ms, compared with 236 ms on the reference, and measured memory stayed close. All 49 targeted WGC tests passed. The larger pool gives the callback room to receive a new frame while another packet is held. The candidate was withheld pending a larger tail comparison. Next isolate the explicit readback wait.

### 5. Use the blocking staging map as the WGC readback wait

The existing stage benchmark attributed about 25 ms to first-frame WGC readback wait on this 4K desktop. Mapping the staging resource directly after submission avoids the explicit query polling, but moved the wait rather than eliminating it. All 64 trials passed. Paired median differences ranged from −1.6 to +3.2 ms and memory stayed close. This path also loses the separate bounded query wait. Reverted the change. Next reduce the amount of HDR work submitted for a region.

### 6. Convert a small HDR region after cropping

The GPU tonemapper was dispatched over the full HDR monitor before a 960 × 540 crop went to staging. Using the existing CPU HDR conversion on only the staged crop improved cold P50/P95 from 218.0/228.0 to 206.4/221.7 ms and prepared from 168.9/183.7 to 159.2/166.6 ms. All 40 trials passed. HDR region peak and parked commit fell by approximately 32 MiB, while parked working set rose by less than 1 MiB. The WGC filter passed its new crop-size policy test. Retained pending wider confirmation. Next measure the same approach on a small window whose entire surface already fits the bound.

### 7. Convert a small full-window HDR frame on the CPU

All 40 WGC trials passed. Paired medians improved by about 4 ms. Parked and peak working set rose by 2.3 and 2.1 MiB, respectively, and commit fell by about 2.5 MiB. The full-window gain was smaller than the crop gain, and the resident increase was less attractive. Reverted the full-window variant. The next round rechecks the pool-depth result with a longer series and a new trial order.

### 8. Confirm WGC pool depth on the 4K desktop

All 180 captures across the one-, two-, and three-buffer variants passed. One buffer took cold P50/P95 from 223.0/227.3 to 215.2/227.5 ms and prepared from 174.4/182.1 to 169.5/176.8 ms. Working set and commit stayed within 0.2 MiB. Two buffers produced no consistent gains. The retained implementation requests one buffer only for a new complete-surface WGC session serving a one-shot snapshot. Reusable, ordered, and continuous captures keep the three-buffer pool. The policy has a targeted regression test. Next examine GDI's full-desktop BitBlt.

### 9. Use the virtual desktop GDI device context

A virtual desktop DC captured the same physical pixels as the monitor DC on this machine. All 72 trials passed. Paired median changes ranged from −1.0 to +0.1 ms and memory stayed close. Desktop prepared P95 rose from 65.0 to 77.9 ms. Reverted the DC change. Next test whether a device-dependent bitmap accelerates full-desktop transfer.

### 10. Stage GDI via a device-dependent bitmap

Copying to a compatible bitmap and using GetDIBits to retrieve the same 32-bit pixels passed all 36 trials. It added approximately 15 ms to cold and prepared paired medians and produced no memory improvement. Reverted the path. Next isolate the CPU conversion store policy.

### 11. Use temporal conversion stores at desktop size

All 40 GDI desktop trials passed. Cold and prepared paired medians moved by less than 0.4 ms and memory stayed close. The native transfer still dominated. Reverted the store-policy experiment. Next try streaming stores on the smaller window and region buffers.

### 12. Use streaming conversion stores for smaller captures

All 72 GDI window and region trials passed. Paired medians moved by approximately −0.3 to +0.5 ms. The prepared window's tail was worse and working set was equivalent. Reverted the threshold change. The GDI group passed 24 targeted unit tests, with five hardware-specific tests ignored. Next look at DXGI's first-present polling interval.

### 13. Shorten DXGI first-present polls from 16 ms to 4 ms

The output still required a presented desktop update. All 72 trials passed, but paired medians moved by approximately ±1 ms. A faster cold region tail came with a slower prepared desktop tail. Reverted the interval change. Next try longer waits to reduce polling overhead.

### 14. Extend DXGI first-present polls to 32 ms

All 72 trials passed. Prepared desktop P50/P95 rose from 90.7/100.2 to 94.2/105.2 ms. Memory was similar and other cases showed no consistent improvement. Reverted the interval change. Next test synchronizing with DWM before the first DXGI acquisition.

### 15. Flush the desktop compositor before polling DXGI

The DWM flush preserved valid output in all 72 trials. Paired medians rose in three of four cells, and prepared desktop P95 increased by about 6.5 ms. Reverted the added synchronization. Next isolate the existing flush before the CPU maps the staging texture.

### 16. Let the blocking DXGI Map submit the staging copy

All 40 desktop trials passed. Cold paired median improved by 1.7 ms but prepared paired median changed by only 0.3 ms and its P95 rose by 4.0 ms. There was no memory advantage. Restored the explicit flush. These DXGI candidates passed 54 targeted unit tests, with six hardware-specific cases ignored. Next measure the time and footprint of preparing the device in advance.

### 17. Prepare the DXGI device before requesting a frame

Prewarming created the D3D11 device without leaving a duplication session active. All 72 trials passed. Prewarming cost about 37 ms more. Prepared desktop and window medians gained about 2.5 ms, while cold medians rose by 35–37 ms because the existing reset rebuilt the device. Parked working set and private commit each grew by about 17 MiB. Reverted the change. Next measure whether rebuilding prepared state is itself a significant device-independent part of first-screenshot latency.

### 18. Reuse lightweight WGC preparation after a screenshot

An ablation skipped rebuilding the prepared state after returning valid pixels. All 128 trials passed. WGC desktop paired medians fell 20–23 ms and window medians 23–26 ms, with working set and commit close to baseline. GDI changed little. The retained implementation closes WGC and keeps its lightweight prepared target and successful Auto selection, clearing pixel history and request state. A reopened window session resolves HDR metadata for the window's current display. Other backends, region sessions, and errors use the existing rebuild path. Targeted tests exercise repeated snapshots, cancellation, fallback, and window HDR metadata refresh. Next isolate the second adapter lookup in WGC worker setup.

### 19. Reuse the resolved DXGI adapter when opening WGC

All 72 desktop and region trials passed. The paired median changes ranged from −1.7 to +2.8 ms. The cold desktop tail rose in this sample and memory stayed close. Reverted the adapter handoff. Next isolate redundant setup messages for default WGC options.

### 20. Omit WGC worker messages that repeat defaults

All 72 trials passed. Paired medians improved by up to 2.7 ms, but cold desktop and window P95 rose and memory was equivalent. Reverted the duplicate-default logic. The WGC and capture lifecycle tests passed for this batch. Next test staging the HDR crop from the original WGC surface.

### 21. Stage an eligible one-shot WGC crop from the original surface

Keeping the native frame alive through staging avoids allocating a full-size intermediate HDR texture. All 48 trials passed. Cold region P50/P95 improved from 209.3/222.3 to 198.1/214.8 ms and prepared from 162.1/181.4 to 150.6/164.0 ms. Both parked and peak commit fell by 64 MiB, with nearly identical working set. Retained for the same small HDR crops used in round 6. Next check the full-frame path when the native texture can be read directly.

### 22. Stage eligible complete WGC desktop and window frames directly

Direct readback cut desktop paired medians by 6–10 ms and parked and peak commit by roughly 64 MiB. On the window it saved about 7 MiB of commit with similar working set and median latency. Two cold desktop pairs failed the fixture color check. Both variants returned the same darkened fixture pixels in both pairs. The remaining 78 results per variant passed. Retained where the native texture has the layout and, for GPU HDR conversion, the shader access the pipeline needs. Reusable and ordered captures use the existing intermediate surface. Next measure whether screen-color querying contributes meaningful overhead.

### 23. Measure the cost of querying the current screen-color effect

With color restoration on and off, all 80 window trials per variant passed. Disabling restoration moved paired medians by −0.2 to +1.5 ms and reduced parked working set by about 0.2 MiB. Kept the normal restoration policy. Next validate the one-buffer choice on a moving desktop fixture.

### 24. Retest one-buffer WGC with motion

A small patch changed every 24 ms while the four verification regions stayed stationary. All 96 captures per variant passed. Desktop paired medians gained 6.5 ms cold and 11.0 ms prepared. Window paired medians changed by less than 2 ms and cold window P95 rose from 195.8 to 204.3 ms. Kept the smaller pool for monitor-backed one-shot screenshots and native monitor crops. Window snapshots keep the three-buffer pool. The final comparison uses a stationary fixture and the same build, DPI, color, and memory settings as the qualified baseline.

## Final comparison

The isolated reference and retained rebuilds ran 40 interleaved process trials per target, backend, and scenario. All 960 attempts per revision passed the geometry and pixel checks. Auto selected WGC in every Auto trial on the HDR fixture. The median prewarm cost fell slightly across all 12 cases.

The measured build subscribed before the first display enumeration, configured WGC's update mode before starting capture, and used one native pool buffer for eligible one-shot monitors and crops. Successful Auto WGC monitor and window snapshots kept their lightweight prepared targets after releasing native access. Eligible snapshots used the original frame directly, and small HDR regions staged the crop before CPU tone mapping.

A follow-up restored the configured HDR conversion for small regions. Direct access to an eligible native texture skips the intermediate copy when the texture supports that conversion. The tables below describe the build measured before this follow-up.

### First usable screenshot

Times are in milliseconds. Each cell shows reference → retained.

| Target | Backend | Cold P50/P95 | Prewarmed P50/P95 | Prewarm cost P50/P95 |
| --- | --- | ---: | ---: | ---: |
| Desktop | Auto | 145.4/158.6 → 130.4/133.6 | 117.1/132.2 → 102.8/106.0 | 28.1/30.5 → 27.8/29.4 |
| Desktop | WGC | 146.7/156.1 → 130.5/136.8 | 117.7/126.0 → 103.0/107.9 | 28.5/30.7 → 27.6/29.9 |
| Desktop | DXGI | 113.2/117.9 → 110.8/118.6 | 90.7/97.0 → 90.8/96.8 | 22.5/24.1 → 21.8/23.7 |
| Desktop | GDI | 80.9/87.4 → 80.2/84.4 | 58.4/66.9 → 58.0/62.9 | 22.6/24.0 → 21.8/23.4 |
| Window | Auto | 108.9/115.8 → 102.6/109.0 | 81.0/89.5 → 78.7/83.5 | 28.0/29.5 → 27.6/30.1 |
| Window | WGC | 107.6/114.2 → 105.8/113.6 | 80.4/88.9 → 77.8/82.1 | 27.8/30.2 → 27.0/29.6 |
| Window | DXGI | 105.0/113.1 → 104.3/109.2 | 83.3/88.5 → 83.3/88.2 | 22.2/24.2 → 21.7/23.5 |
| Window | GDI | 24.1/27.4 → 23.4/24.9 | 2.1/2.4 → 2.1/2.5 | 22.2/23.2 → 21.7/23.0 |
| Region | Auto | 140.5/152.1 → 120.1/125.9 | 112.8/124.1 → 92.3/98.1 | 27.7/29.4 → 27.5/29.3 |
| Region | WGC | 140.3/153.7 → 119.6/127.2 | 111.1/126.4 → 92.4/98.3 | 28.1/30.1 → 27.3/30.8 |
| Region | DXGI | 105.2/114.6 → 103.5/110.3 | 83.7/91.0 → 82.7/87.6 | 21.9/24.0 → 21.8/23.6 |
| Region | GDI | 32.9/36.0 → 29.6/34.8 | 9.9/12.9 → 9.2/12.6 | 22.2/24.3 → 21.5/23.3 |

### Process memory

Memory is in MiB. Parked values use the P50 after dropping the frame and waiting 60 ms. Peak values use the process lifetime counter at P95. Each cell shows reference → retained.

| Target | Backend | Scenario | Parked/peak working set | Parked/peak commit |
| --- | --- | --- | ---: | ---: |
| Desktop | Auto | cold | 59.7/109.7 → 59.7/109.6 | 139.6/192.9 → 75.6/129.0 |
| Desktop | Auto | prepared | 59.8/109.7 → 59.7/109.5 | 139.5/192.9 → 75.6/128.9 |
| Desktop | WGC | cold | 59.8/109.8 → 59.7/109.6 | 139.6/193.0 → 75.6/129.0 |
| Desktop | WGC | prepared | 59.7/109.8 → 59.7/109.7 | 139.5/193.0 → 75.6/129.0 |
| Desktop | DXGI | cold | 50.8/100.9 → 50.9/100.9 | 73.7/127.2 → 73.7/127.1 |
| Desktop | DXGI | prepared | 50.8/100.9 → 50.8/100.9 | 73.7/127.2 → 73.6/127.2 |
| Desktop | GDI | cold | 45.7/108.9 → 45.7/108.9 | 2.6/70.0 → 2.6/70.0 |
| Desktop | GDI | prepared | 45.7/108.9 → 45.7/108.9 | 2.6/70.0 → 2.6/70.0 |
| Window | Auto | cold | 30.8/52.1 → 30.7/52.0 | 25.7/46.3 → 18.4/39.0 |
| Window | Auto | prepared | 30.8/52.2 → 30.8/52.1 | 25.8/46.3 → 18.4/39.1 |
| Window | WGC | cold | 30.8/52.0 → 30.8/52.1 | 25.7/46.2 → 18.5/39.1 |
| Window | WGC | prepared | 30.8/52.2 → 30.8/52.0 | 25.7/46.5 → 18.5/39.1 |
| Window | DXGI | cold | 21.9/43.3 → 21.9/43.1 | 44.7/65.7 → 44.7/65.5 |
| Window | DXGI | prepared | 21.9/43.2 → 21.8/43.1 | 44.7/65.6 → 44.6/65.5 |
| Window | GDI | cold | 13.9/19.9 → 13.9/19.9 | 2.5/9.0 → 2.4/8.9 |
| Window | GDI | prepared | 13.9/19.9 → 13.9/19.9 | 2.5/9.0 → 2.4/8.9 |
| Region | Auto | cold | 29.7/50.0 → 30.5/50.4 | 109.5/131.2 → 13.3/34.8 |
| Region | Auto | prepared | 29.7/50.0 → 30.5/50.3 | 109.5/131.1 → 13.3/34.6 |
| Region | WGC | cold | 29.7/49.9 → 30.5/50.2 | 109.5/131.1 → 13.3/34.5 |
| Region | WGC | prepared | 29.7/50.0 → 30.5/50.3 | 109.5/131.2 → 13.4/34.6 |
| Region | DXGI | cold | 20.8/41.0 → 20.8/41.0 | 43.6/65.6 → 43.6/65.4 |
| Region | DXGI | prepared | 20.8/41.1 → 20.8/40.9 | 43.6/65.5 → 43.6/65.3 |
| Region | GDI | cold | 18.2/24.0 → 18.1/23.9 | 2.5/9.0 → 2.5/9.0 |
| Region | GDI | prepared | 18.2/24.0 → 18.1/24.0 | 2.5/9.0 → 2.5/9.0 |

### Verification

The existing Release stage and desktop-session benchmarks also completed for both revisions. One attempt of the retained DXGI stage example timed out during a repeated acquisition on the idle desktop. The matched rerun used the same repainting fixture for both revisions and all 14 invocations succeeded.

The retained build passed 146 targeted Rust tests covering the display cache, Auto selection, WGC, snapshot cleanup, first-frame deadlines, FFI layout and target handling, stage timing, and HDR conversion. Clippy with warnings denied and formatting checks passed. The native trials used one Windows x64 system, with separate coverage for a moving fixture in round 24.

## Reproduction

Build the Release example from `snow-crates` in the Windows performance target directory. Give the reference archive its own Cargo target directory and save both executables separately. The first final attempt shared a Cargo target directory with the reference archive and reused a capture library built during an experiment. Its results were discarded. The Python driver runs one process at a time and writes the raw rows and a percentile summary.

```powershell
cargo build --locked --release --target x86_64-pc-windows-msvc `
    --target-dir ../build/windows-msvc-performance/cargo `
    -p snow-capture-c --example first_screenshot_benchmark
python crates/snow-capture-c/scripts/perf/run_first_screenshot_trials.py `
    --exe "reference=<reference executable>" --exe "candidate=<candidate executable>" `
    --output ../build/windows-msvc-performance/screenshot-study/compare.csv --samples 40
```
