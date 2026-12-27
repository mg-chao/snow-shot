//! Fixed-work animation encoding and MP4 replay. Verify output with support/check_animation.py.
//! Usage: OUTPUT.{gif,apng,webp} ui|cursor|corners|sparse64|gradient|idle WIDTH HEIGHT FRAMES FPS
//!        live|offline|bar|plain [veryfast|medium|ultrafast|placebo] [quality] [conversion-workers]
use anyhow::{Result, bail};
use snow_recording_export::{
    ExportFormat, StreamingEncoder, StreamingEncoderConfig,
    clip::{ClipExportOptions, ClipExportPlan, ClipExportTarget, ClipSource},
    streaming::reencode_source_quality,
};
use snow_recording_model::{PlaybackOverlay, VideoEncodeConfig, VideoEncodingSpeed};
use std::{path::PathBuf, time::Instant};

fn paint(pixels: &mut [u8], width: usize, i: usize, scene: &str) {
    let height = pixels.len() / (width * 4);
    let left = (i * 13) % (width / 2);
    for (y, row) in pixels.chunks_exact_mut(width * 4).enumerate() {
        for (x, pixel) in row.chunks_exact_mut(4).enumerate() {
            let tile = ((x / 48 + y / 48) % 2) as u8 * 24;
            let color = match scene {
                // Start flat to force a local palette for the second scene.
                "corners" | "sparse64" if i == 0 => [40, 70, 100, 255],
                // At 640x360 the scene establishes 135 colors. Rotate exactly
                // 64 colors in an opaque row at the color table size boundary.
                "sparse64" => {
                    let t = if i >= 2 && y == 0 && x < 64 {
                        64 + (x + i) % 64
                    } else {
                        (x / 8 + y / 8 * 11) % 135
                    };
                    [
                        ((t % 6) * 40) as u8,
                        ((t / 6 % 5) * 48) as u8,
                        ((t / 30) * 60) as u8,
                        255,
                    ]
                }
                // Two small edits whose rectangle covers the entire canvas.
                "corners" if (x < 14 && y < 14) || (x >= width - 14 && y >= height - 14) => {
                    let level = if (x < 14) == (i % 2 == 1) { 255 } else { 0 };
                    [level, level, level, 255]
                }
                "corners" => [((x / 8 % 8) * 32) as u8, ((y / 8 % 8) * 32) as u8, 128, 255],
                "gradient" => [
                    (x + y + i * 3) as u8,
                    (2 * x + y / 2 + i * 5) as u8,
                    (x / 2 + 3 * y + i * 2) as u8,
                    255,
                ],
                "ui" if (left..left + width / 4).contains(&x)
                    && (height / 4..3 * height / 4).contains(&y) =>
                {
                    [220, 110, 40, 255]
                }
                "cursor" if (left..left + 16).contains(&x) && (20..44).contains(&y) => [255; 4],
                _ => [tile + 40, tile + 70, tile + 100, 255],
            };
            pixel.copy_from_slice(&color);
        }
    }
}

fn main() -> Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    if cfg!(debug_assertions) || !(7..=10).contains(&args.len()) {
        bail!("use a performance Release build and the arguments in the module documentation");
    }
    let output = PathBuf::from(&args[0]);
    let format = match output.extension().and_then(|s| s.to_str()) {
        Some("gif") => ExportFormat::Gif,
        Some("apng") => ExportFormat::Apng,
        Some("webp") => ExportFormat::Webp,
        _ => bail!("expected gif, apng or webp"),
    };
    let scene = args[1].as_str();
    let width: u32 = args[2].parse()?;
    let height: u32 = args[3].parse()?;
    let count: u64 = args[4].parse()?;
    let fps = args[5].parse()?;
    let mode = args[6].as_str();
    if !matches!(
        scene,
        "ui" | "gradient" | "cursor" | "corners" | "sparse64" | "idle"
    ) || (scene == "sparse64" && width < 64)
        || width < 32
        || height < 44
        || count == 0
        || fps == 0
        || u64::from(width) * u64::from(height) > 8192 * 8192
    {
        bail!("invalid scene, frame count or canvas");
    }
    let speed = match args.get(7).map(String::as_str).unwrap_or("veryfast") {
        "ultrafast" => VideoEncodingSpeed::UltraFast,
        "veryfast" => VideoEncodingSpeed::VeryFast,
        "medium" => VideoEncodingSpeed::Medium,
        "placebo" => VideoEncodingSpeed::Placebo,
        _ => bail!("invalid preset"),
    };
    let video = VideoEncodeConfig {
        speed,
        quality: args.get(8).map_or(Ok(80), |s| s.parse())?,
    };
    if video.quality > 100 || (args.len() == 10 && matches!(mode, "bar" | "plain")) {
        bail!("quality must be 0..=100 and worker overrides require live or offline mode");
    }
    let config = StreamingEncoderConfig {
        format,
        video,
        loop_animated_images: true,
        ..StreamingEncoderConfig::mp4(output.clone(), width, height, fps)
    };
    let mut sample = vec![0; width as usize * height as usize * 4];
    let mut samples = Vec::new();
    let mut finish_ms = 0.;
    let elapsed_ms = if matches!(mode, "bar" | "plain") {
        let dir = tempfile::tempdir()?;
        let path = dir.path().join("source.mp4");
        let mut source = StreamingEncoderConfig::mp4(path.clone(), width, height, fps);
        source.video = VideoEncodeConfig {
            quality: reencode_source_quality(video.quality),
            speed: VideoEncodingSpeed::VeryFast,
        };
        source.encode_threads = 1;
        let mut capture = StreamingEncoder::builder(source.clone())
            .pad_animation_canvas()
            .create()?;
        for i in 0..if scene == "idle" { 1 } else { count } {
            paint(&mut sample, width as usize, i as usize, scene);
            capture.push_rgba_frame_at_pts(i, &sample)?;
        }
        capture.finish_at_pts(count)?;
        let clip = ClipSource::open(&path, source)?;
        let range = clip.range(0, clip.frame_count())?;
        let options = ClipExportOptions {
            target: Some(ClipExportTarget {
                format,
                maximum_size: (width, height),
                fps,
                video,
                codec: config.codec,
                execution_mode: config.execution_mode,
                loop_images: true,
                audio_bitrate_kbps: 160,
            }),
            playback_overlay: if mode == "bar" {
                PlaybackOverlay::ProgressBar {
                    height: 4,
                    rgba: [22, 119, 255, 255],
                }
            } else {
                PlaybackOverlay::None
            },
            ..Default::default()
        };
        let plan = ClipExportPlan::new(clip.into(), range, &options)?;
        let start = Instant::now();
        plan.export(&output, &Default::default(), |_| {})?;
        start.elapsed().as_secs_f64() * 1000.
    } else {
        let builder = StreamingEncoder::builder(config);
        let mut encoder = match mode {
            "live" => builder.create()?,
            "offline" => builder.offline_output_with_preset(None).create()?,
            _ => bail!("invalid mode"),
        };
        if let Some(workers) = args.get(9) {
            encoder.set_conversion_threads(workers.parse()?)?;
        }
        for i in 0..count {
            paint(&mut sample, width as usize, i as usize, scene);
            let start = Instant::now();
            encoder.push_rgba_frame_at_pts(i, &sample)?;
            samples.push(start.elapsed().as_secs_f64() * 1000.);
        }
        let stop = Instant::now();
        let report = encoder.finish_at_pts(count)?;
        finish_ms = stop.elapsed().as_secs_f64() * 1000.;
        assert_eq!(report.encoded_frames + report.coalesced_frames, count);
        #[cfg(feature = "bench-timing")]
        for (stage, values) in report.timings.stages {
            eprintln!(
                "{stage} {:.4}",
                values.iter().sum::<std::time::Duration>().as_secs_f64() * 1000. / count as f64
            );
        }
        samples.sort_by(f64::total_cmp);
        samples.iter().sum::<f64>() + finish_ms
    };
    let p95 = samples
        .get(samples.len() * 95 / 100)
        .copied()
        .unwrap_or_default();
    let bytes = output.metadata()?.len();
    println!(
        "format,scene,mode,width,height,frames,fps,ms,ms_per_frame,p95_push_ms,finish_ms,bytes"
    );
    println!(
        "{format:?},{scene},{mode},{width},{height},{count},{fps},{elapsed_ms:.3},{:.4},{p95:.3},{finish_ms:.3},{bytes}",
        elapsed_ms / count as f64
    );
    Ok(())
}
