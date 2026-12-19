//! Encode a scrolling desktop or measure a decoded MP4 against the same RGBA chart.
//! Run the two modes separately to exclude the decoder from resource measurements.
//! Encode and export print the actual encoder, picture or slot count, and throughput.
//! Measure prints pictures, fps, longest gap, then luma, text, detail, motion, chroma
//! and worst-frame luma PSNR. Empty fields indicate metrics with no samples.
#[path = "support/mp4.rs"]
mod mp4;

use anyhow::{Context, Result, bail, ensure};
use ffmpeg_next::{self as ffmpeg, Rescale};
use snow_recording_export::{
    ExportExecutionMode, ExportFormat, StreamingEncoder, StreamingEncoderConfig,
    clip::{ClipExportOptions, ClipExportOutcome, ClipExportPlan, ClipExportTarget},
    resize::RecordingResizePlan,
};
use snow_recording_model::{PlaybackOverlay, VideoCodec, VideoEncodingSpeed};
use std::{
    fs,
    path::Path,
    sync::Arc,
    time::{Duration, Instant},
};

const BAR_HEIGHT: u32 = 12;

fn check_encoder(mode: ExportExecutionMode, name: &str, hardware: bool) -> Result<()> {
    ensure!(
        mode != ExportExecutionMode::HardwareOnly || hardware,
        "hardware encoding required, but {name} opened in software mode"
    );
    Ok(())
}

fn check_duration(seconds: f64, fps: u32, slots: u64) -> Result<()> {
    ensure!(
        (seconds * f64::from(fps) - slots as f64).abs() < 0.5,
        "unexpected duration {seconds}s for {slots} slots at {fps} fps"
    );
    Ok(())
}

struct Desktop {
    scene: String,
    chart: Vec<u8>,
    frame: Vec<u8>,
    w: usize,
    h: usize,
}

impl Desktop {
    fn render(&mut self, pts: usize) -> &[u8] {
        let (w, h) = (self.w, self.h);
        let pts = if self.scene == "held" {
            pts / 30 * 30
        } else {
            pts
        };
        let top = h * 3 / 4;
        if self.scene == "drag" {
            // A moving rectangular window with a scene cut and a one-pixel outline.
            self.frame.copy_from_slice(&self.chart);
            let dx = (pts * 17) % (w / 2);
            let dy = (pts * 5) % (h / 2);
            for y in 0..h / 2 {
                let source = (y + top + pts / 30 * h / 3) % h * w * 4;
                let start = ((y + dy) * w + dx) * 4;
                let row = &mut self.frame[start..start + w * 2];
                row.copy_from_slice(&self.chart[source..source + w * 2]);
                if y == 0 || y == h / 2 - 1 {
                    row.fill(255);
                }
                row[..4].fill(255);
                row[w * 2 - 4..].fill(255);
            }
            return &self.frame;
        }
        let shift = if pts % 60 < 36 {
            pts % 60 * 3
        } else {
            (60 - pts % 60) * 11
        };
        for (y, row) in self.frame.chunks_exact_mut(w * 4).enumerate() {
            let split = w * 2;
            if y < top {
                // Stationary light text beside a scrolling editor.
                let start = y * w * 4;
                let other = ((y + shift) % top) * w * 4 + split;
                row[..split].copy_from_slice(&self.chart[start..start + split]);
                row[split..].copy_from_slice(&self.chart[other..other + split]);
            } else {
                let start = y * w * 4;
                row.copy_from_slice(&self.chart[start..start + w * 4]);
                row[split..].rotate_left((pts * 7 % (w / 2)) * 4);
            }
            // One-pixel moving caret against both dark and light UI.
            if y % 80 < 18 && y < top {
                let x = (pts * 13 % w) * 4;
                row[x..x + 4].copy_from_slice(&[237, 32, 94, 255]);
            }
        }
        &self.frame
    }
}

fn encode(
    args: &[String],
    mut desktop: Desktop,
    config: StreamingEncoderConfig,
    slots: u64,
) -> Result<()> {
    let fps = config.fps;
    let paced = match args[10].as_str() {
        "paced" => true,
        "capacity" => false,
        _ => bail!("expected paced or capacity"),
    };
    let builder = StreamingEncoder::builder(config.clone());
    #[cfg(target_os = "macos")]
    let mut native = None;
    #[cfg(target_os = "macos")]
    let builder = if args[7] == "native" {
        use snow_macos::compositor::{Compositor, Nv12Writer};
        use snow_media::{PixelFormat, geometry::PixelSize};
        let size = PixelSize::new(config.width, config.height)?;
        native = Some((
            Compositor::new(size, PixelFormat::Bgra8, 3)?,
            Nv12Writer::new(size, size)?,
        ));
        builder.native_input(PixelFormat::Nv12)
    } else if args[7] == "rgba" {
        builder
    } else {
        builder.srgb_input()
    };
    let mut encoder = builder.create()?;
    let (name, hardware) = encoder.opened_video_encoder();
    check_encoder(config.execution_mode, name, hardware)?;
    let start = Instant::now();
    let mut pts = 0;
    let mut count = 0;
    while pts < slots {
        if paced {
            let due = start + Duration::from_secs_f64(pts as f64 / fps as f64);
            std::thread::sleep(due.saturating_duration_since(Instant::now()));
            pts = pts.max((start.elapsed().as_secs_f64() * fps as f64) as u64);
            if pts >= slots {
                break;
            }
        }
        if desktop.scene == "held" && !pts.is_multiple_of(30) {
            pts += 1;
            continue;
        }
        let pixels = desktop.render(pts as usize);
        #[cfg(target_os = "macos")]
        if let Some((producer, writer)) = &mut native {
            use snow_macos::{MacError, compositor::RgbaOverlay};
            let image = producer.compose_with_overlays(
                &[],
                &[RgbaOverlay {
                    x: 0,
                    y: 0,
                    width: config.width,
                    height: config.height,
                    stride: config.width as usize * 4,
                    bytes: pixels,
                }],
                true,
            )?;
            let deadline = Instant::now() + Duration::from_secs(3);
            loop {
                encoder.poll_native_packets()?;
                match writer.convert(&image) {
                    Ok(surface) => {
                        encoder.push_native_frame_at_pts(pts, surface)?;
                        break;
                    }
                    Err(MacError::Timeout) if Instant::now() < deadline => {
                        std::thread::sleep(Duration::from_micros(100))
                    }
                    Err(e) => return Err(e.into()),
                }
            }
        } else {
            encoder.push_rgba_frame_at_pts(pts, pixels)?;
        }
        #[cfg(not(target_os = "macos"))]
        encoder.push_rgba_frame_at_pts(pts, pixels)?;
        pts += 1;
        count += 1;
    }
    let report = encoder.finish_at_pts(slots)?;
    ensure!(report.video_packets == count && report.encoded_frames == count && count > 0);
    println!(
        "{},{count},{:.2}",
        report.video_encoder,
        count as f64 / start.elapsed().as_secs_f64()
    );
    Ok(())
}

fn export(
    case: &str,
    input: &Path,
    source_quality: u8,
    mut config: StreamingEncoderConfig,
    slots: u64,
) -> Result<String> {
    let output = std::mem::replace(&mut config.output_path, input.into());
    let mode = config.execution_mode;
    let bar = matches!(case, "bar" | "halfbar");
    let scale = matches!(case, "half" | "halfbar");
    let target = ClipExportTarget {
        format: ExportFormat::Mp4,
        maximum_size: if scale {
            (config.width / 2, config.height / 2)
        } else {
            (config.width, config.height)
        },
        fps: config.fps,
        codec: config.codec,
        video: config.video,
        execution_mode: mode,
        loop_images: false,
        audio_bitrate_kbps: 160,
    };
    config.video.quality = source_quality;
    let source = mp4::open_source(config)?;
    let duration = Duration::from_micros(source.duration_us).as_secs_f64();
    check_duration(duration, target.fps, slots)?;
    // ClipSource rounds a partial final slot up, even for a sub-millisecond muxing offset.
    let range = source.range(0, slots)?;
    let options = ClipExportOptions {
        target: Some(target),
        playback_overlay: if bar {
            PlaybackOverlay::ProgressBar {
                height: BAR_HEIGHT,
                rgba: [22, 119, 255, 255],
            }
        } else {
            PlaybackOverlay::None
        },
        ..Default::default()
    };
    let plan = ClipExportPlan::new(Arc::new(source), range, &options)?;
    ensure!(!plan.reuses_source(), "benchmark requires a video encode");
    let start = Instant::now();
    let outcome = plan.export(&output, &Default::default(), |_| {})?;
    let elapsed = start.elapsed().as_secs_f64();
    let ClipExportOutcome::Written(artifact) = outcome else {
        bail!("benchmark requires a video encode");
    };
    let (name, hardware) = artifact
        .opened_video_encoder()
        .context("missing video encoder")?;
    check_encoder(mode, name, hardware)?;
    Ok(format!("{name},{slots},{:.2}", slots as f64 / elapsed))
}

#[derive(Default)]
struct ErrorSum {
    total: u64,
    count: u64,
}
impl ErrorSum {
    fn add(&mut self, error: i32) {
        self.total += (error * error) as u64;
        self.count += 1;
    }
    fn psnr(&self) -> Option<f64> {
        (self.count > 0)
            .then(|| 10.0 * (255.0 * 255.0 * self.count as f64 / self.total as f64).log10())
    }
}

fn measure(mut desktop: Desktop, path: &Path, fps: u32, slots: u64) -> Result<String> {
    use ffmpeg::{format::Pixel, frame::Video};
    let mut input = ffmpeg::format::input(path)?;
    let stream = input
        .streams()
        .best(ffmpeg::media::Type::Video)
        .context("missing video")?;
    let index = stream.index();
    let base = stream.time_base();
    let expected_frames = stream.frames();
    let duration = stream.duration() as f64 * f64::from(base);
    check_duration(duration, fps, slots)?;
    let mut decoder = ffmpeg::codec::context::Context::from_parameters(stream.parameters())?
        .decoder()
        .video()?;
    let (w, h) = (decoder.width() as usize, decoder.height() as usize);
    ensure!(
        w >= 64 && h >= 64 && w <= desktop.w && h <= desktop.h && (w | h).is_multiple_of(2),
        "unexpected output size {w}x{h}"
    );
    // Exclude the same strip on every path. Keep a four-row margin above the bar
    // when the bottom quarter still has at least four detail rows left to score.
    let bar = BAR_HEIGHT as usize;
    let margin = if h / 4 >= bar + 8 { 4 } else { 0 };
    let scored_rows = h - bar - margin;
    let plan = RecordingResizePlan::new(desktop.w as u32, desktop.h as u32, w as u32, h as u32);
    let resize = (w, h) != (desktop.w, desktop.h);
    let mut scaled = if resize {
        vec![0; w * h * 4]
    } else {
        Vec::new()
    };
    let mut previous = vec![0i16; w * h];
    let [mut luma, mut text, mut detail, mut motion, mut uv]: [ErrorSum; 5] = Default::default();
    let mut last = None;
    let mut count = 0i64;
    let mut gap = 0;
    let mut worst = f64::INFINITY;
    let mut frame = Video::empty();
    let mut drain = |decoder: &mut ffmpeg::decoder::Video| -> Result<()> {
        loop {
            match decoder.receive_frame(&mut frame) {
                Ok(()) => {}
                Err(ffmpeg::Error::Eof) => break,
                Err(ffmpeg::Error::Other { errno }) if errno == ffmpeg::error::EAGAIN => break,
                Err(e) => return Err(e.into()),
            }
            ensure!(
                frame.format() == Pixel::YUV420P
                    && (frame.width() as usize, frame.height() as usize) == (w, h)
            );
            let pts = frame
                .pts()
                .context("missing PTS")?
                .rescale(base, (1, fps as i32));
            ensure!(
                pts >= 0 && pts < slots as i64 && last.is_none_or(|p| pts > p),
                "invalid PTS {pts}"
            );
            gap = gap.max(pts - last.unwrap_or(-1) - 1);
            let mut reference = desktop.render(pts as usize);
            if resize {
                plan.resize_into(reference, &mut scaled);
                reference = &scaled;
            }
            let mut current = ErrorSum::default();
            // Compare against limited-range BT.709 and the uncompressed left-sited chroma grid.
            for y in 0..scored_rows {
                let row = &frame.data(0)[y * frame.stride(0)..][..w];
                let mut left = 0;
                for (x, &pixel) in row.iter().enumerate() {
                    let i = y * w + x;
                    let rgb = &reference[i * 4..];
                    // Independent Q16 reference, rounding once per sample.
                    let yref = 16
                        + ((11966 * i32::from(rgb[0])
                            + 40254 * i32::from(rgb[1])
                            + 4064 * i32::from(rgb[2])
                            + 32768)
                            >> 16);
                    let error = i32::from(pixel) - yref;
                    current.add(error);
                    if y < h * 3 / 4 {
                        if x > 0 && (yref - left).abs() >= 12 {
                            text.add(error);
                        }
                    } else if x < w / 2 {
                        detail.add(error);
                    }
                    if count > 0 && x >= w / 2 {
                        motion.add(error - i32::from(previous[i]));
                    }
                    previous[i] = error as i16;
                    left = yref;
                    if x % 2 == 0 && y % 2 == 0 {
                        let a = i.saturating_sub(usize::from(x > 0));
                        let channel = |c: usize| {
                            let sample = |s: usize| {
                                i32::from(reference[s * 4 + c])
                                    + i32::from(reference[(s + w) * 4 + c])
                            };
                            sample(a) + 2 * sample(i) + sample(i + 1)
                        };
                        let (r, g, b) = (channel(0), channel(1), channel(2));
                        // The two-row [1 2 1] sum also needs a factor of 1/8.
                        let u = 128 + ((-6596 * r - 22189 * g + 28785 * b + 262144) >> 19);
                        let v = 128 + ((28785 * r - 26145 * g - 2640 * b + 262144) >> 19);
                        for (plane, ideal) in [(1, u), (2, v)] {
                            uv.add(
                                i32::from(frame.data(plane)[y / 2 * frame.stride(plane) + x / 2])
                                    - ideal,
                            );
                        }
                    }
                }
            }
            worst = worst.min(current.psnr().context("no visible luma samples")?);
            luma.total += current.total;
            luma.count += current.count;
            last = Some(pts);
            count += 1;
        }
        Ok(())
    };
    for (s, packet) in input.packets() {
        if s.index() == index {
            decoder.send_packet(&packet)?;
            drain(&mut decoder)?;
        }
    }
    decoder.send_eof()?;
    drain(&mut decoder)?;
    ensure!(
        count > 0 && (expected_frames == 0 || expected_frames == count),
        "decoded {count} of {expected_frames} frames"
    );
    gap = gap.max(slots as i64 - last.unwrap() - 1);
    let scores = [luma, text, detail, motion, uv].map(|error| {
        error
            .psnr()
            .map(|score| format!("{score:.3}"))
            .unwrap_or_default()
    });
    Ok(format!(
        "{count},{:.3},{gap},{},{worst:.3}",
        count as f64 / duration,
        scores.join(",")
    ))
}

fn main() -> Result<()> {
    ensure!(
        !cfg!(debug_assertions) && cfg!(feature = "bench-timing"),
        "use performance preset"
    );
    let args: Vec<_> = std::env::args().skip(1).collect();
    ensure!(
        args.len() >= 11,
        "MODE CHART MP4 WIDTH HEIGHT FPS SLOTS BACKEND CODEC QUALITY PACING|SOURCE [SOURCE_QUALITY]"
    );
    let (w, h, fps, slots) = (
        args[3].parse::<usize>()?,
        args[4].parse::<usize>()?,
        args[5].parse::<u32>()?,
        args[6].parse::<u64>()?,
    );
    ensure!(
        (128..=4096).contains(&w)
            && (128..=4096).contains(&h)
            && (w | h) % 2 == 0
            && (1..=240).contains(&fps)
            && (2..=36000).contains(&slots)
    );
    snow_recording_export::ffmpeg_util::ensure_ffmpeg_initialized()?;
    let mut config = StreamingEncoderConfig::mp4((&args[2]).into(), w as u32, h as u32, fps);
    config.video.quality = args[9].parse()?;
    config.video.speed = VideoEncodingSpeed::VeryFast;
    config.execution_mode = match args[7].as_str() {
        "software" | "rgba" => ExportExecutionMode::SoftwareOnly,
        "cpu" => ExportExecutionMode::HardwareOnly,
        #[cfg(target_os = "macos")]
        "native" => ExportExecutionMode::HardwareOnly,
        _ => bail!("unknown backend"),
    };
    config.codec = match args[8].as_str() {
        "264" => VideoCodec::H264,
        "265" => VideoCodec::H265,
        _ => bail!("unknown codec"),
    };
    if args[0] != "measure" {
        ensure!(
            !config.output_path.exists(),
            "choose an unused MP4 output path"
        );
    }
    if matches!(args[0].as_str(), "bar" | "plain" | "half" | "halfbar") {
        ensure!(args.len() == 12);
        let row = export(
            &args[0],
            Path::new(&args[10]),
            args[11].parse()?,
            config,
            slots,
        )?;
        println!("{row}");
        return Ok(());
    }
    let chart = fs::read(&args[1])?;
    ensure!(chart.len() == w * h * 4);
    let scene = std::env::var("MP4_SCENE").unwrap_or_else(|_| String::from("scroll"));
    ensure!(matches!(scene.as_str(), "scroll" | "drag" | "held"));
    let desktop = Desktop {
        scene,
        frame: vec![0; chart.len()],
        chart,
        w,
        h,
    };
    match args[0].as_str() {
        "measure" => {
            println!("{}", measure(desktop, &config.output_path, fps, slots)?);
            Ok(())
        }
        "encode" => encode(&args, desktop, config, slots),
        _ => bail!("unknown mode"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn desktop(scene: &str) -> Desktop {
        Desktop {
            scene: scene.into(),
            w: 128,
            h: 128,
            frame: vec![0; 128 * 128 * 4],
            chart: (0..128 * 128 * 4).map(|i| (i % 251) as u8).collect(),
        }
    }

    #[test]
    fn hardware_only_rejects_fallback_even_for_a_hardware_capable_encoder() {
        use ExportExecutionMode::*;
        assert!(check_encoder(HardwareOnly, "libx264", false).is_err());
        assert!(check_encoder(HardwareOnly, "h264_mf", false).is_err());
        assert!(check_encoder(HardwareOnly, "h264_mf", true).is_ok());
        assert!(check_encoder(HardwarePreferred, "libx264", false).is_ok());
    }

    #[test]
    fn changing_only_the_codec_encodes_and_preserves_the_source_transfer() -> Result<()> {
        use ffmpeg::{codec, color::TransferCharacteristic};
        let dir = tempfile::tempdir()?;
        let input = dir.path().join("h264.mp4");
        let mut config = StreamingEncoderConfig::mp4(input.clone(), 128, 128, 30);
        let builder = StreamingEncoder::builder(config.clone());
        #[cfg(target_os = "macos")]
        let builder = builder.srgb_input();
        let mut encoder = builder.create()?;
        encoder.push_rgba_frame_at_pts(0, desktop("held").render(0))?;
        encoder.finish_at_pts(30)?;

        let output = dir.path().join("hevc.mp4");
        config.output_path = output.clone();
        config.codec = VideoCodec::H265;
        export("plain", &input, config.video.quality, config, 30)?;
        let parameters = mp4::video_parameters(&output)?;
        assert_eq!(parameters.id(), codec::Id::HEVC);
        let decoder = codec::Context::from_parameters(parameters)?
            .decoder()
            .video()?;
        let expected = if cfg!(target_os = "macos") {
            TransferCharacteristic::IEC61966_2_1
        } else {
            TransferCharacteristic::BT709
        };
        assert_eq!(decoder.color_transfer_characteristic(), expected);
        Ok(())
    }

    #[test]
    fn held_export_ignores_only_subframe_rounding_at_the_endpoint() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let input = dir.path().join("held.mp4");
        let mut config = StreamingEncoderConfig::mp4(input.clone(), 128, 128, 30);
        config.video.speed = VideoEncodingSpeed::VeryFast;
        let mut encoder = StreamingEncoder::create(config.clone())?;
        let mut scene = desktop("held");
        for pts in [0, 30, 60] {
            encoder.push_rgba_frame_at_pts(pts, scene.render(pts as usize))?;
        }
        // The MP4 movie clock can round 61/30 seconds up to 2034 ms.
        encoder.finish_at_duration_ms(2034)?;
        measure(desktop("held"), &input, 30, 61)?;

        let output = dir.path().join("bar.mp4");
        config.output_path = output.clone();
        export("bar", &input, config.video.quality, config.clone(), 61)?;
        let scores = measure(desktop("held"), &output, 30, 61)?;
        assert!(scores.starts_with("61,"), "{scores}");

        for slots in [60, 62] {
            config.output_path = dir.path().join(format!("wrong-{slots}.mp4"));
            assert!(export("bar", &input, config.video.quality, config.clone(), slots).is_err());
            assert!(!config.output_path.exists());
        }
        Ok(())
    }

    #[test]
    fn minimum_size_exports_measure_detail_and_only_report_motion_between_pictures() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let input = dir.path().join("held.mp4");
        let mut config = StreamingEncoderConfig::mp4(input.clone(), 128, 128, 30);
        config.video.speed = VideoEncodingSpeed::VeryFast;
        let mut encoder = StreamingEncoder::create(config.clone())?;
        encoder.push_rgba_frame_at_pts(0, desktop("held").render(0))?;
        encoder.finish_at_pts(30)?;

        for (case, pictures) in [("half", 1), ("halfbar", 30)] {
            let output = dir.path().join(format!("{case}.mp4"));
            config.output_path = output.clone();
            let row = export(case, &input, config.video.quality, config.clone(), 30)?;
            assert!(row.starts_with("libx264,30,"), "{row}");
            let scores = measure(desktop("held"), &output, 30, 30)?;
            let fields: Vec<_> = scores.split(',').collect();
            assert_eq!(fields.len(), 9);
            assert_eq!(fields[0].parse::<usize>()?, pictures);
            assert_eq!(fields[2].parse::<usize>()?, 30 - pictures);
            assert!(fields[5].parse::<f64>()?.is_finite(), "{scores}");
            assert_eq!(fields[6].is_empty(), pictures == 1);
            assert!(!scores.contains("NaN"), "{scores}");
        }
        Ok(())
    }

    #[test]
    fn reference_depends_on_presentation_time_even_after_skips_or_seeks() {
        for scene in ["scroll", "held", "drag"] {
            let mut desktop = desktop(scene);
            let first = desktop.render(0).to_vec();
            assert_eq!(desktop.render(29) == first, scene == "held");
            let next = desktop.render(30).to_vec();
            assert_ne!(first, next);
            assert_eq!(desktop.render(0), first);
            assert_eq!(desktop.render(30), next);
        }
    }

    #[test]
    fn psnr_uses_pooled_squared_errors_and_full_code_value_peak() {
        let mut errors = ErrorSum::default();
        assert_eq!(errors.psnr(), None);
        errors.add(0);
        assert!(errors.psnr().unwrap().is_infinite());
        errors.add(-255);
        assert!((errors.psnr().unwrap() - 3.0103).abs() < 0.0001);
    }
}
