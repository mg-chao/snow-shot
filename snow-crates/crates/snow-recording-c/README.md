# Recording build profiles

Standalone `snow-recording-c`, `snow-screen-recorder`, and `snow-recording-runtime`
builds enable the `legacy-capture` and `hdr-encoding` Cargo features by default.
The two features can be selected independently. `legacy-capture` provides
`RecordingSession`, `snow_recording_session_create`,
`snow_recording_session_stop_and_export`, and the synchronous macOS C interface.

Snow Shot uses `default-features = false` on Windows and macOS. Both application
builds support SDR direct and deferred recording, editing, trim, playback and
recovery of existing bundles. Re-encoding HDR sources produces tone-mapped SDR.
An unchanged whole-file copy preserves the original bytes. Explicit P010 encoder
input fails before output or staging files are created.

On macOS, `ffmpeg[snow-shot-macos-minimal]` uses 8-bit software HEVC and retains
VideoToolbox hardware encoding. The standalone `ffmpeg[snow-macos-media]` profile
provides Main10 for the HDR recording harness.

On Windows, `ffmpeg[snow-shot-minimal]` provides the application's MP4, GIF,
APNG, and WebP outputs, including 8-bit SDR H.265 and audio. It retains Matroska
input for old `.snowrec` bundles. Standalone users that create old Matroska
intermediates or export AVI should use `ffmpeg[snow-recording-compat]`, which
extends that profile with Main10 encoding, Matroska/AVI muxing, MPEG4/MP3 encoding,
and MP3 parsing and decoding. HDR output also requires the `hdr-encoding` Cargo
feature.
