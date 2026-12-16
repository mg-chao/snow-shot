# Snow Shot recording API

Build the C library and Snow Shot together using the same
[`snow_recording.h`](include/snow_recording.h). Initialize each versioned
configuration with its current version constant and the size of that structure.
A mismatched configuration fails validation.

Use `snow_recording_session_create_direct` for every recording. Cursor, mouse,
keyboard and webcam effects are composited during capture. When the output
needs a progress bar or playback time, record a separate MP4 using
`snow_recording_reencode_source_quality` and set
`playback_overlay` to the requested overlay. The timer reserves keyboard space.
Set `animation_source` for post-processed animation targets and Choose at export.
Keep the selected MP4 codec, preset and hardware preference for this capture.
The encoder extends the edges of odd or undersized canvases to meet 4:2:0 and
HEVC size requirements. Opening the clip restores the original canvas before
scaling or applying playback effects.

Direct GIF, APNG and WebP recordings use the same image encoders as clip exports.
GIF uses the quality setting for its palette. APNG stays lossless and maps the
encoding preset to compression effort. WebP uses both quality and compression
effort. Live capture caps APNG at level 6 and WebP at method 5 to limit
per-frame work. Offline renders can use the full compression range. The MP4
export preset applies only to MP4 output.

For a direct MP4 that may be upgraded in place, set `retain_capture_identity`
to 1. Playback overlays enable this automatically. Both modes publish the MP4
without overwriting an existing file.

After stopping capture, use `snow_recording_session_take_capture` to obtain the
identity recorded before publication. Use the same handle for every attempt
with `snow_recording_capture_prepare_mp4_upgrade`,
`snow_recording_capture_prepare_export` or `snow_recording_capture_open_clip`.
Release it with `snow_recording_capture_destroy` after binding or opening the clip.
For trimming, pass playback options when preparing the clip export. Both paths
use the final frame grid after trimming and speed changes. The timer scales with
the keyboard overlay, while progress bar height is measured in final output pixels.
Unedited MP4 audio tracks can be remuxed without another AAC encode.

Keep the source until the export succeeds or the user chooses to discard it.
Destroy each task before retrying or discarding. Destroying a source handle
preserves the file. Trim sessions keep their original recording.

Windows and macOS record SDR. MP4 supports H.264 and 8-bit HEVC. Snow Shot also
exports GIF, APNG, WebP and M4A. Native GPU conversion extends canvas edges
before chroma subsampling. If native surfaces are unavailable, hardware
encoding can still accept CPU input. Hardware preference permits software
fallback only within the selected MP4 codec.

The clip reader rejects HDR video. The encoder rejects P010 input before
creating output or staging files.

The Windows FFmpeg profile is `snow-shot-minimal`. The macOS app and media
harness share `snow-shot-macos-minimal`, including VideoToolbox support.
