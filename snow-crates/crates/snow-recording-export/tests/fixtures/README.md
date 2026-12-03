# Legacy container fixture

`legacy-matroska-h264.mkv` is a generated 16 × 16, 10 FPS fixture containing
three lossless H.264 YUV420 frames (Y = 60, 120, 180; U = V = 128).
It uses no captured or third-party media. The compatibility FFmpeg Matroska
muxer generated it; the application profile must import and trim it without
requiring that muxer or adding compatibility output formats to the installer.

# HDR decoder fixtures

These original, self-generated fixtures let HDR decoding, tone mapping, trimming,
and recovery tests run against an FFmpeg prefix containing only the 8-bit x265
encoder. They are test inputs and are not packaged in Snow Shot.

Both files contain losslessly encoded 32 × 24 YUV420P10LE HEVC (`hvc1`), limited
range BT.2020 primaries/nonconstant luminance with SMPTE ST 2084 (PQ) transfer,
at a 1/30 second time base. Chroma samples are 512. Each picture has uniform luma:

| File | Picture PTS | Luma | Duration |
| --- | --- | --- | --- |
| `hdr10-two-frame.mp4` | 0, 15 | 256, 512 | 30 ticks |
| `hdr10-sparse.mp4` | 0, 30, 60 | 256, 512, 768 | 90 ticks |

Generated with the repository's pre-Main8-only Windows static FFmpeg
63.1.100 / libavformat 63.1.100 and libx265 build, using
`generate_hdr_fixtures.c`. This source uses no capture or external media.
Container encoder version metadata can differ when regenerating with another
FFmpeg version; decoded pixels, color description, PTS and durations are the
contract.

To regenerate, compile the generator against a Main10-capable FFmpeg prefix,
link the libraries listed by its `libavformat`/`libavcodec` pkg-config metadata,
then run:

```text
generate_hdr_fixtures hdr10-two-frame.mp4 hdr10-sparse.mp4
```

Checked-in SHA-256:

```text
hdr10-two-frame.mp4 b0e41f1e23e221b1449efbad2fdf151f2b8fca763aabdc1b028af8a3ed2afc39
hdr10-sparse.mp4    baebdc9317fc02aa773c5f416dee8270181cb1d9913778973d3a2169ef34a19b
```

# HEVC alpha fixture

`hevc-alpha.mp4` contains two synthetic, lossless 64 × 64 YUVA420P pictures
at 10 FPS. The first has luma 72, alpha 64 on the left half and 192 on the
right. The second has luma 144 and swaps the alpha values. U and V are 128.
The small canvas exercises software decoding without a graphics device.

To regenerate, write planar Y, U, V and A bytes for each picture. The x265
build requires `ENABLE_ALPHA=ON`.

```text
x265 --input hevc-alpha.yuv --input-res 64x64 --input-csp i420 --input-depth 8 --fps 10 --frames 2 --alpha --preset ultrafast --ctu 16 --keyint 1 --lossless --no-info --no-repeat-headers --pools none --frame-threads 1 --colorprim bt709 --transfer bt709 --colormatrix bt709 --output hevc-alpha.hevc
```

Keep the initial non-picture NAL units and all picture NAL units. Removing
headers repeated after the first slice keeps each base layer and its alpha
layer in the same access unit. FFmpeg muxes the resulting Annex B stream into MP4.

```text
ffmpeg -f hevc -r 10 -i hevc-alpha.hevc -map 0:v:0 -c:v copy -tag:v hvc1 hevc-alpha.mp4
```
