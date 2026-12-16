//! Measure playback export from a synthetic fixed-rate MP4 with no desktop permissions.
//! Prepare the recording outside the timed process. Use a performance preset.
use anyhow::{Result, bail};
use snow_recording_export::{
    ExportFormat, StreamingEncoder, StreamingEncoderConfig,
    clip::{ClipExportOptions, ClipExportPlan, ClipExportTarget, ClipSource},
    streaming::reencode_source_quality,
};
use snow_recording_model::{PlaybackOverlay, PlaybackSpeed, VideoEncodeConfig, VideoEncodingSpeed};
use std::{fs, path::Path, sync::Arc, time::Instant};

const FPS: u32 = 60;
const FRAMES: u64 = 180;
const DURATION_MS: u64 = 3000;

const QUALITY: u8 = 80;

fn capture_profile(path: &Path, width: u32, height: u32) -> StreamingEncoderConfig {
    StreamingEncoderConfig {
        video: VideoEncodeConfig {
            quality: reencode_source_quality(QUALITY),
            speed: VideoEncodingSpeed::VeryFast,
        },
        encode_threads: 1,
        ..StreamingEncoderConfig::mp4(path.into(), width, height, FPS)
    }
}

fn prepare(root: &Path, width: u32, height: u32, scene: &str) -> Result<()> {
    let moving = match scene {
        "static" => false,
        "moving" => true,
        _ => bail!("source must be static or moving"),
    };
    if width < 256 || height < 256 || width > 4096 || height > 4096 {
        bail!("fixture dimensions must be in 256..=4096");
    }
    if root.exists() {
        bail!("fixture directory already exists");
    }
    fs::create_dir_all(root)?;
    let video = root.join("source.mp4");
    let mut encoder = StreamingEncoder::create(capture_profile(&video, width, height))?;
    let mut pixels = snow_memory::RasterBuffer::zeroed(width as usize * height as usize * 4);
    let count = if moving { FRAMES } else { 1 };
    for index in 0..count {
        for (y, row) in pixels.chunks_exact_mut(width as usize * 4).enumerate() {
            for (x, pixel) in row.chunks_exact_mut(4).enumerate() {
                let tile = ((x / 48 + y / 48) % 2) as u8 * 24;
                let active = moving
                    && ((x as u64 + index * 13) % u64::from(width)) < 180
                    && (200..700).contains(&y);
                let color = if active {
                    [220, 110, 40, 255]
                } else {
                    [tile + 40, tile + 70, tile + 100, 255]
                };
                pixel.copy_from_slice(&color);
            }
        }
        pixels = encoder.push_raster_rgba_frame_at_pts(index, pixels)?;
        pixels.resize(width as usize * height as usize * 4, 0);
    }
    encoder.finish_at_duration_ms(DURATION_MS)?;
    Ok(())
}

fn export_options(
    source: &ClipSource,
    case: &str,
    hardware: bool,
    speed: PlaybackSpeed,
) -> Result<ClipExportOptions> {
    let playback_overlay = match case {
        "none" => PlaybackOverlay::None,
        "bar" => PlaybackOverlay::ProgressBar {
            height: PlaybackOverlay::DEFAULT_BAR_HEIGHT,
            rgba: [22, 119, 255, 255],
        },
        "time" => PlaybackOverlay::PlaybackTime { rgba: [255; 4] },
        _ => bail!("case must be none, bar or time"),
    };
    // All cases, including "none", encode from the higher-quality capture to the same target.
    Ok(ClipExportOptions {
        target: Some(ClipExportTarget {
            format: ExportFormat::Mp4,
            maximum_size: source.canvas(),
            fps: FPS,
            codec: source.config.codec,
            video: VideoEncodeConfig {
                quality: QUALITY,
                ..source.config.video
            },
            hardware,
            loop_images: false,
            audio_bitrate_kbps: 160,
        }),
        speed,
        playback_overlay,
        ..Default::default()
    })
}

fn render(
    root: &Path,
    output: &Path,
    case: &str,
    hardware: bool,
    threads: u8,
    speed: PlaybackSpeed,
) -> Result<()> {
    let input = root.join("source.mp4");
    let mut config = capture_profile(&input, 0, 0);
    config.encode_threads = threads;
    let source = ClipSource::open(&input, config)?;
    let options = export_options(&source, case, hardware, speed)?;
    let range = source.range(0, source.frame_count())?;
    let (width, height) = source.canvas();
    let plan = ClipExportPlan::new(Arc::new(source), range, &options)?;
    if plan.reuses_source() {
        bail!("benchmark requires a video encode for every case");
    }
    let start = Instant::now();
    plan.export(output, &Default::default(), |_| {})?;
    let elapsed = start.elapsed().as_secs_f64();
    let frames = speed
        .output_frame_count(range.duration_us(), FPS)
        .map_err(anyhow::Error::msg)?;
    println!("width,height,overlay,prefer_hardware,threads,elapsed_ms,fps,bytes,speed_percent");
    println!(
        "{width},{height},{case},{hardware},{threads},{:.3},{:.3},{},{}",
        elapsed * 1000.0,
        frames as f64 / elapsed,
        fs::metadata(output)?.len(),
        speed.percent()
    );
    Ok(())
}

fn main() -> Result<()> {
    if cfg!(debug_assertions) || !cfg!(feature = "bench-timing") {
        bail!("use the performance preset's Release environment and --features bench-timing");
    }
    let args: Vec<_> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("prepare") if args.len() == 5 => prepare(
            Path::new(&args[1]),
            args[2].parse()?,
            args[3].parse()?,
            &args[4],
        ),
        Some("render") if matches!(args.len(), 6 | 7) => {
            let hardware = match args[4].as_str() {
                "0" => false,
                "1" => true,
                _ => bail!("hardware must be 0 or 1"),
            };
            render(
                Path::new(&args[1]),
                Path::new(&args[2]),
                &args[3],
                hardware,
                args[5].parse()?,
                PlaybackSpeed::from_percent(args.get(6).map_or(Ok(100), |value| value.parse())?)
                    .map_err(anyhow::Error::msg)?,
            )
        }
        _ => bail!(
            "usage: prepare DIR WIDTH HEIGHT static|moving; render DIR OUTPUT none|bar|time 0|1 THREADS [SPEED_PERCENT]"
        ),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn baseline_and_overlays_encode_at_the_same_target_quality() -> Result<()> {
        let directory = tempfile::tempdir()?;
        let root = directory.path().join("fixture");
        prepare(&root, 256, 256, "static")?;
        let input = root.join("source.mp4");
        let source = ClipSource::open(&input, capture_profile(&input, 0, 0))?;
        let range = source.range(0, source.frame_count())?;
        assert_eq!(
            source.config.video.quality,
            reencode_source_quality(QUALITY)
        );
        for hardware in [false, true] {
            for case in ["none", "bar", "time"] {
                let options = export_options(&source, case, hardware, PlaybackSpeed::default())?;
                let target = options.target.as_ref().unwrap();
                assert_eq!(target.video.quality, QUALITY);
                assert_eq!(target.hardware, hardware);
                let plan = ClipExportPlan::new(Arc::new(source.clone()), range, &options)?;
                assert!(!plan.reuses_source(), "{case} should encode");
            }
        }
        Ok(())
    }
}
