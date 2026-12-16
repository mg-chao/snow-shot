# Snow Shot recording API

Build the C library and Snow Shot together using the same
[`snow_recording.h`](include/snow_recording.h). Initialize each versioned
configuration with its current version constant and the size of that structure.
A mismatched configuration fails validation.

Use `snow_recording_session_create_direct` for a final output or
`snow_recording_session_create_deferred` to choose the output after capture.
For trimming, prepare an export plan, check whether it can reuse the source,
then deliver it to the selected destination.

Windows and macOS record SDR. MP4 supports H.264 and 8-bit HEVC. Snow Shot also
exports GIF, APNG, WebP and M4A. When hardware encoding is requested but
unavailable, Snow Shot can use software with the same codec.

Trimming and interrupted-session recovery use the same clip reader. Current
recordings have a version 3 or 4 bundle footer, version 4 render metadata,
version 6 input events and, when present, version 3 webcam metadata. The reader
rejects earlier formats and HDR video. The encoder rejects P010 input before
creating output or staging files.

The Windows FFmpeg profile is `snow-shot-minimal`. The macOS app and media
harness share `snow-shot-macos-minimal`, including VideoToolbox support.
