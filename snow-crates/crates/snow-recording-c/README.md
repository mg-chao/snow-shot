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
Set `animation_source` for animation targets and Choose at export. Odd canvases
are padded for MP4 and cropped back when the clip is opened. Small regions use
H.264 if HEVC cannot encode them.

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
exports GIF, APNG, WebP and M4A. When hardware encoding is requested but
unavailable, Snow Shot can use software with the same codec.

The clip reader rejects HDR video. The encoder rejects P010 input before
creating output or staging files.

The Windows FFmpeg profile is `snow-shot-minimal`. The macOS app and media
harness share `snow-shot-macos-minimal`, including VideoToolbox support.
