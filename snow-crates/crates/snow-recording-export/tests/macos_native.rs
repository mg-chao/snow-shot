#![cfg(target_os = "macos")]
use snow_macos::compositor::{Compositor, Nv12Writer, RgbaOverlay};
use snow_media::{PixelFormat, geometry::PixelSize};
use snow_recording_export::{
    ExportExecutionMode, ExportFormat, SoftwareH264Priority, StreamingEncoder,
    StreamingEncoderConfig, VideoCodec,
};

// The first strip is a set of swatches followed by a repeating neutral
// red/blue/green/white block. Below it are an edge and two one-pixel strokes.
fn color_chart(size: PixelSize) -> Vec<u8> {
    let colors = [
        [255, 0, 0, 255],
        [0, 0, 255, 255],
        [0, 255, 0, 255],
        [255; 4],
        [0, 0, 0, 255],
        [128, 128, 128, 255],
        [176, 191, 74, 255],
    ];
    let mut pixels = Vec::with_capacity(size.byte_len(4).unwrap());
    for y in 0..size.height {
        for x in 0..size.width {
            let color = match y {
                0..48 if x < 200 => x / 40,
                0..48 if x < 240 => 5,
                0..48 if x >= 280 => 6,
                0..48 => (y % 2) * 2 + x % 2,
                48..96 => u32::from(x >= 160),
                96..144 => u32::from(x == 160),
                _ => u32::from(x == 161),
            };
            pixels.extend(colors[color as usize]);
        }
    }
    pixels
}

fn check_sdr(frame: &ffmpeg_next::frame::Video) {
    use ffmpeg_next::{chroma, color, format};
    assert_eq!(frame.format(), format::Pixel::YUV420P);
    assert_eq!(frame.color_space(), color::Space::BT709);
    assert_eq!(frame.color_primaries(), color::Primaries::BT709);
    assert_eq!(
        frame.color_transfer_characteristic(),
        color::TransferCharacteristic::IEC61966_2_1
    );
    assert_eq!(frame.color_range(), color::Range::MPEG);
    assert_eq!(frame.chroma_location(), chroma::Location::Left);
    for (x, y, expected) in [
        (16, 24, [63, 102, 240]),
        (56, 24, [32, 240, 118]),
        (96, 24, [173, 42, 26]),
        (136, 24, [235, 128, 128]),
        (176, 24, [16, 128, 128]),
        (216, 24, [126, 128, 128]),
        (256, 24, [63, 128, 128]),
        (296, 24, [170, 78, 126]),
        (160, 72, [32, 206, 148]), // Left-sited chroma weights this edge 1/4 red, 3/4 blue.
        (160, 120, [32, 171, 179]),
        (160, 168, [63, 137, 209]),
        (162, 168, [63, 137, 209]),
    ] {
        let actual = [0, 1, 2].map(|plane| {
            let sub = if plane == 0 { 1 } else { 2 };
            let row = (y / sub) * frame.stride(plane);
            frame.data(plane)[row + x / sub]
        });
        assert!(
            actual
                .into_iter()
                .zip(expected)
                .all(|(a, e)| a.abs_diff(e) <= 8),
            "at {x},{y}: {actual:?}, expected {expected:?}"
        );
    }
}

fn recording_config(
    path: &std::path::Path,
    size: PixelSize,
    codec: VideoCodec,
) -> StreamingEncoderConfig {
    let mut config = StreamingEncoderConfig {
        loop_animated_images: false,
        output_path: path.to_owned(),
        format: ExportFormat::Mp4,
        width: size.width,
        height: size.height,
        fps: 30,
        codec,
        prefer_hardware_h264: true,
        execution_mode: ExportExecutionMode::HardwareOnly,
        software_h264_priority: SoftwareH264Priority::X264First,
        video: Default::default(),
        encode_threads: 1,
        audio: Vec::new(),
    };
    config.video.quality = 95;
    config
}

fn round_trip(format: PixelFormat, codec: VideoCodec, source: bool) {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("native.mp4");
    let size = PixelSize::new(318, 190).unwrap();
    let chart = color_chart(size);
    let mut writer = Nv12Writer::new(size).unwrap();
    let mut compositor = Compositor::new(size, PixelFormat::Bgra8, 4).unwrap();
    let builder =
        StreamingEncoder::builder(recording_config(&path, size, codec)).native_input(format);
    let mut encoder = if source {
        builder.recording_source()
    } else {
        builder
    }
    .create()
    .unwrap();
    for pts in 0..8 {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
        let frame = loop {
            let rendered = compositor
                .compose_with_overlays(
                    &[],
                    &[RgbaOverlay {
                        x: 0,
                        y: 0,
                        width: size.width,
                        height: size.height,
                        stride: size.width as usize * 4,
                        bytes: &chart,
                    }],
                    true,
                )
                .and_then(|frame| writer.convert(&frame));
            match rendered {
                Ok(frame) => break frame,
                Err(snow_macos::MacError::Timeout) if std::time::Instant::now() < deadline => {
                    encoder.poll_native_packets().unwrap();
                    std::thread::sleep(std::time::Duration::from_millis(1));
                }
                Err(error) => panic!("{error}"),
            }
        };
        assert_eq!(frame.format(), format);
        encoder.push_native_frame_at_pts(pts, frame).unwrap();
    }
    let report = encoder.finish_at_pts(8).unwrap();
    assert!(report.used_hardware_video_encoder);
    assert_eq!(report.encoded_frames, 8);
    check_recording(&path, size, codec);
}

fn check_recording(path: &std::path::Path, size: PixelSize, codec: VideoCodec) {
    let mut input = ffmpeg_next::format::input(path).unwrap();
    let stream = input
        .streams()
        .best(ffmpeg_next::media::Type::Video)
        .unwrap();
    if codec == VideoCodec::H265 {
        assert_eq!(stream.parameters().id(), ffmpeg_next::codec::Id::HEVC);
        assert_eq!(
            unsafe { (*stream.parameters().as_ptr()).codec_tag },
            u32::from_le_bytes(*b"hvc1")
        );
    }
    let index = stream.index();
    let context =
        ffmpeg_next::codec::context::Context::from_parameters(stream.parameters()).unwrap();
    let mut decoder = context.decoder().video().unwrap();
    let mut count = 0;
    let mut observe = |decoded: &ffmpeg_next::frame::Video| {
        assert_eq!(
            (decoded.width(), decoded.height()),
            (size.width, size.height)
        );
        check_sdr(decoded);
        count += 1;
    };
    let mut decoded = ffmpeg_next::frame::Video::empty();
    for (stream, packet) in input.packets() {
        if stream.index() == index {
            decoder.send_packet(&packet).unwrap();
            while decoder.receive_frame(&mut decoded).is_ok() {
                observe(&decoded);
            }
        }
    }
    decoder.send_eof().unwrap();
    while decoder.receive_frame(&mut decoded).is_ok() {
        observe(&decoded);
    }
    assert_eq!(count, 8);
}
#[test]
#[ignore = "requires a native Metal device and VideoToolbox H.264 hardware encoder"]
fn native_sdr_h264_round_trip() {
    round_trip(PixelFormat::Nv12, VideoCodec::H264, false);
    round_trip(PixelFormat::Nv12, VideoCodec::H264, true);
}
#[test]
#[ignore = "requires a native Metal device and VideoToolbox HEVC hardware encoder"]
fn native_sdr_hevc_round_trip() {
    round_trip(PixelFormat::Nv12, VideoCodec::H265, false);
    round_trip(PixelFormat::Nv12, VideoCodec::H265, true);
}

fn cpu_sdr_round_trip(codec: VideoCodec, hardware: bool, offline: bool) {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("cpu.mp4");
    let size = PixelSize::new(318, 190).unwrap();
    let chart = color_chart(size);
    let mut builder = StreamingEncoder::builder(recording_config(&path, size, codec)).srgb_input();
    if !hardware {
        builder = builder.software_only();
    }
    if offline {
        builder = builder.offline_output();
    }
    let mut encoder = builder.create().unwrap();
    for pts in 0..8 {
        encoder.push_rgba_frame_at_pts(pts, &chart).unwrap();
    }
    let report = encoder.finish_at_pts(8).unwrap();
    assert_eq!(report.used_hardware_video_encoder, hardware);
    check_recording(&path, size, codec);
}

#[test]
fn software_sdr_uses_the_native_chroma_filter() {
    for codec in [VideoCodec::H264, VideoCodec::H265] {
        cpu_sdr_round_trip(codec, false, false);
        cpu_sdr_round_trip(codec, false, true);
    }
}

#[test]
#[ignore = "requires the VideoToolbox hardware encoders"]
fn offline_cpu_input_uses_the_native_chroma_filter() {
    for codec in [VideoCodec::H264, VideoCodec::H265] {
        cpu_sdr_round_trip(codec, true, true);
    }
}

#[test]
fn sdr_profile_rejects_native_p010_and_software_fallback_before_staging() {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("recording.mp4");
    let size = PixelSize::new(320, 240).unwrap();
    let builder = StreamingEncoder::builder(recording_config(&path, size, VideoCodec::H265))
        .native_input(PixelFormat::P010);
    for input in [builder.clone(), builder.software_only()] {
        assert!(matches!(
            input.create(),
            Err(snow_recording_export::RecordingExportError::InvalidConfig(message))
                if message.contains("NV12 SDR")
        ));
    }
    assert_eq!(directory.path().read_dir().unwrap().count(), 0);
}

#[test]
#[ignore = "requires a native Metal device"]
fn native_pool_is_bounded_and_leases_survive_pool() {
    let mut compositor =
        Compositor::new(PixelSize::new(16, 16).unwrap(), PixelFormat::Bgra8, 2).unwrap();
    let first = compositor.compose(&[], true).unwrap();
    let second = compositor.compose(&[], false).unwrap();
    assert!(matches!(
        compositor.compose(&[], true),
        Err(snow_macos::MacError::Timeout)
    ));
    drop(second);
    assert!(compositor.compose(&[], true).is_ok());
    drop(compositor);
    let cpu = first.to_cpu().unwrap();
    assert!(cpu.bytes.chunks_exact(4).all(|p| p == [0, 0, 0, 255]));
}

#[test]
#[ignore = "requires a native Metal device; no screen permission needed"]
fn metal_effect_tiles_preserve_top_left_position_and_premultiplied_alpha() {
    use snow_macos::compositor::RgbaOverlay;
    let mut compositor =
        Compositor::new(PixelSize::new(16, 16).unwrap(), PixelFormat::Bgra8, 4).unwrap();
    let rgba = [128, 0, 0, 128, 0, 255, 0, 255, 0, 0, 255, 255, 0, 0, 0, 0];
    let image = compositor
        .compose_with_overlays(
            &[],
            &[RgbaOverlay {
                x: 3,
                y: 5,
                width: 2,
                height: 2,
                stride: 8,
                bytes: &rgba,
            }],
            false,
        )
        .unwrap();
    let cpu = image.to_cpu().unwrap();
    let pixel = |x: usize, y: usize| &cpu.bytes[(y * 16 + x) * 4..(y * 16 + x + 1) * 4];
    assert_eq!(pixel(0, 0), &[0, 0, 0, 0]);
    assert!(pixel(3, 5)[2].abs_diff(128) <= 2, "{:?}", pixel(3, 5));
    assert!(pixel(3, 5)[3].abs_diff(128) <= 2);
    assert_eq!(pixel(4, 5), &[0, 255, 0, 255]);
    assert_eq!(pixel(3, 6), &[255, 0, 0, 255]);
    assert_eq!(pixel(4, 6), &[0, 0, 0, 0]);
}

#[test]
fn compositor_rejects_the_retired_p010_output() {
    let size = PixelSize::new(16, 16).unwrap();
    assert!(matches!(
        Compositor::new(size, PixelFormat::P010, 2),
        Err(snow_macos::MacError::Unsupported(_))
    ));
}
