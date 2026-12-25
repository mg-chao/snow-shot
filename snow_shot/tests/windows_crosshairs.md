# Windows crosshair cursors

Snow Shot replaces its Windows crosshair cursors with a transparent bitmap containing a white
cross and a black outline. The shared 32×32 RGBA artwork has hotspot `(16,16)`. Qt scales this
artwork for the current display. Capture scales it to the displayed pointer dimensions.
Both use nearest-neighbor sampling. Qt keeps the logical hotspot `(16,16)` and an even physical
raster centered on Qt's rounded hotspot, preventing a one-pixel offset at custom display scales.
Capture rounds the scaled hotspot up to the white center pixel, including odd physical raster
sizes.

Screenshot and recording compositors receive the cursor image and hotspot in physical desktop
pixels. Fixed single-output Desktop Duplication recordings use the pointer delivered with the
frame on both CPU and GPU. A hidden pointer stays hidden. When that observation is unavailable,
Snow Shot uses the same Win32 sampler as screenshots, follow-mouse and multi-output recordings.

The Win32 sampler combines the cursor metric of the display under the pointer with
**Accessibility > Mouse pointer and touch > Size**. At 150% display scale, size 5 uses a
144×144 pointer even if `GetIconInfo` exposes a 48×48 bitmap. Before using a local `.cur` file,
the sampler compares its default image and hotspot with the live shared cursor. If they match,
it loads the entry for the displayed size, which can have different artwork and a different
hotspot. If they differ, it keeps the live cursor's pixels, dimensions and hotspot.

While sampling, Snow Shot rechecks the shared cursor every 250 ms so it can detect a
`SetSystemCursor` replacement or restoration even when the handle and scheme stay the same.
When a scheme image cannot be loaded, the sampler uses a native bitmap or sized copy and
retries transient failures after 250 ms. Explicitly sized application copies keep their own
dimensions.

Windows' stock `IDC_CROSS` may use monochrome AND/XOR pixels that invert the desktop beneath
the cursor. Snow Shot replaces that stock cursor when saving screenshots and recording frames.
Copies of the stock resource with identical pixels are also substituted. Other application-owned
cursors, including the fixture's colored marker and Snow Shot's brush previews, retain their own
rendering. Capture does not change another application's live pointer.

## Build and launch the stock cursor fixture

From the repository root in PowerShell:

```powershell
scripts/build.ps1 -Preset windows-msvc-debug -Target snow-shot-recapture-cursor-native-e2e-test
& .\build\windows-msvc-debug\snow_shot\test-bin\Debug\snow-shot-recapture-cursor-native-e2e-test.exe `
  --run-native --native-editor --stock-crosshair -platform windows
```

The external Win32 window is titled **Native cursor regression**. Its client area contains black,
gray, and white vertical bands and uses the actual shared `LoadCursorW(nullptr, IDC_CROSS)` cursor.
Move the pointer across the bands to observe the native cursor's background-dependent appearance.
Drag the title bar to move the fixture to another monitor. Close the window or press Escape while
it has keyboard focus to exit.

The fixture borrows the stock cursor and never calls `DestroyCursor` on it. Its default marker mode
creates and destroys its own cursor after destroying the window and unregistering its class.
The shared RGBA view remains valid for the process lifetime. Snow Shot caches Qt
cursors and separately owns `CreateIconIndirect` cursor handles for immediate native selection.
It deletes the temporary color/mask bitmaps after creation and calls `DestroyCursor` on these
owned handles when the application cache is destroyed.

## Reproduce screenshots and recordings

1. Launch Snow Shot with `scripts/run-snow-shot.ps1 -Preset windows-msvc-debug`, then launch the
   stock fixture using the command above.
2. In Snow Shot's screenshot settings, choose **DXGI** for **Screenshot capture API** and enable
   **Show Cursor**. Place the pointer over the gray band, start a normal screenshot with the
   configured shortcut, and save it. The saved pointer must have a white fill and black outline.
3. Start another screenshot and use its recapture action while the pointer is over the fixture.
   Check that the selection cursor and the captured fixture cursor both use the custom artwork.
   Hiding the captured cursor must remove only the cursor layer.
4. Choose **DXGI** for **Recording capture API**. Record an area containing the fixture with the
   recording cursor control enabled. Move the pointer across all three bands, stop, and inspect
   the recording. The cursor colors must remain white and black throughout. Repeat with the cursor
   control disabled and check that no pointer is recorded.
5. Repeat the screenshot and recording checks with **WGC** and **GDI**. Native cursor sampling
   covers these paths. Desktop Duplication also matches its pointer shape to the stock resource.
6. Repeat at Windows display scales of **100%**, **125%**, **150%**, and **200%**. Restart the fixture after
   changing a display's scale. On mixed-DPI systems, move the fixture to each display and also move
   Snow Shot's pinned image/recording canvas between displays. Check the cursor's size, centered
   hotspot, and stable colors. Repeated screenshot selection updates must not flicker.
7. Repeat with pointer sizes **1** and **5**. Compare the arrow, text pointer, and crosshair.
   Change the pointer size during a recording and then switch schemes at the same size. Check
   the current recording and the next screenshot for the new artwork and size with the tip
   or center on the same pixel. The Win32 sampler checks settings and the current display
   scale once a second while sampling. Moving between displays picks up the destination
   scale immediately. Restore the original pointer settings after the check.

The fixture uses temporary windows only. The automated test below isolates its Snow Shot settings,
restores the pointer position and confinement, and shuts down capture when it finishes.

## Focused validation

The native test requires an unlocked Windows desktop and moves/confines the pointer while it runs.
For the stock crosshair it measures the pointer with `GetFramePointerShape` on the target
display before Snow Shot starts capture. A driver that does not expose a separate DXGI pointer
cannot provide this independent size check and the test reports a setup failure.
Run only this regression:

```powershell
ctest --test-dir build/windows-msvc-debug -C Debug --output-on-failure `
  -R '^snow-shot-recapture-stock-crosshair-native-e2e-test$'
```

The equivalent direct command, also useful before CTest registration has been regenerated, is:

```powershell
& .\build\windows-msvc-debug\snow_shot\test-bin\Debug\snow-shot-recapture-cursor-native-e2e-test.exe `
  --run-native --native-target --stock-crosshair -platform windows
```

The regression captures the naturally entered stock cursor, covers it with an application-owned
green marker, hands input back to the external window, and recaptures without moving the pointer.
It compares the cursor patch against the shared artwork composited over the captured desktop,
using the expected display dimensions and the custom artwork's scaled hotspot.
It also checks that restoring input restores the green marker. This provides a negative control
for accidentally replacing unrelated cursors.

Evidence is saved under `cursor-e2e-evidence/stock-crosshair/` relative to the working directory:
`natural.png`, `overlay.png`, `recapture.png`, and `restored.png`. The log reports capture backend,
displayed cursor size, normalized hotspot, and whether the custom pixels matched. CTest's
working directory is the target's build directory. A setup/capture failure is not a passing run.
