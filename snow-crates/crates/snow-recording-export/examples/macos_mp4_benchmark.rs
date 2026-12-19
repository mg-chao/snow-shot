//! Offscreen BGRA-to-MP4 recording capacity, including encoder drain.
//! Use the macOS performance preset. No screen or audio permissions required.
//! `fps` measures completed frames per wall-clock second. Paced runs also
//! report `accepted_fps` over the scheduled capture window.
//! A run is valid only if every accepted frame produces one MP4 video packet.
#[cfg(target_os = "macos")]
fn main() -> anyhow::Result<()> {
    use anyhow::{bail, ensure};
    use snow_macos::{
        MacError,
        compositor::{Compositor, Nv12Writer, RgbaOverlay},
    };
    use snow_media::{PixelFormat, geometry::PixelSize};
    use snow_recording_export::{
        ExportExecutionMode, StreamingEncoder, StreamingEncoderConfig, VideoCodec,
    };
    use snow_recording_model::VideoEncodingSpeed;
    use std::time::{Duration, Instant};

    let args: Vec<_> = std::env::args().skip(1).collect();
    ensure!(!cfg!(debug_assertions), "use Release");
    ensure!(
        (7..=9).contains(&args.len()),
        "OUTPUT WIDTH HEIGHT FRAMES native|cpu|software h264|h265 PACING_FPS (0 for capacity) [medium|veryfast [CONVERSION_THREADS]]"
    );
    let size = PixelSize::new(args[1].parse()?, args[2].parse()?)?;
    let frames: u64 = args[3].parse()?;
    let rate: u32 = args[6].parse()?;
    ensure!(
        (2..=4096).contains(&size.width)
            && (2..=4096).contains(&size.height)
            && size.width.is_multiple_of(2)
            && size.height.is_multiple_of(2)
            && (1..=36000).contains(&frames)
            && rate <= 240
    );
    let fps = if rate == 0 { 60 } else { rate };
    let mut config = StreamingEncoderConfig::mp4((&args[0]).into(), size.width, size.height, fps);
    config.video.quality = 80;
    config.video.speed = match args.get(7).map(String::as_str) {
        None | Some("medium") => VideoEncodingSpeed::Medium,
        Some("veryfast") => VideoEncodingSpeed::VeryFast,
        _ => bail!("unknown preset"),
    };
    let preset = config.video.speed.as_x264_preset();
    config.codec = match args[5].as_str() {
        "h264" => VideoCodec::H264,
        "h265" => VideoCodec::H265,
        _ => bail!("unknown codec"),
    };
    config.execution_mode = match args[4].as_str() {
        "native" | "cpu" => ExportExecutionMode::HardwareOnly,
        "software" => ExportExecutionMode::SoftwareOnly,
        _ => bail!("unknown input path"),
    };
    let workers = args.get(8).map(|value| value.parse::<u8>()).transpose()?;
    ensure!(
        workers.is_none_or(|count| args[4] == "software" && (1..=4).contains(&count)),
        "conversion override requires software encoding and 1 to 4 threads"
    );
    // Alternate two held surfaces. Include fine chroma edges and a moving window.
    let mut producer = Compositor::new(size, PixelFormat::Bgra8, 4)?;
    let mut inputs = Vec::new();
    for offset in [0, 13] {
        let mut pixels = vec![0; size.byte_len(4)?];
        for (i, pixel) in pixels.chunks_exact_mut(4).enumerate() {
            let x = i % size.width as usize;
            let y = i / size.width as usize;
            let value = (x / 8 + y / 8) as u8;
            let color = if (x + offset) % 512 < 128 && y % 512 < 256 {
                [230, (x + offset) as u8, 40, 255]
            } else {
                [value, value ^ 127, (y / 4) as u8, 255]
            };
            pixel.copy_from_slice(&color);
        }
        inputs.push(producer.compose_with_overlays(
            &[],
            &[RgbaOverlay {
                x: 0,
                y: 0,
                width: size.width,
                height: size.height,
                stride: size.width as usize * 4,
                bytes: &pixels,
            }],
            true,
        )?);
    }
    let builder = StreamingEncoder::builder(config);
    let mut writer = (args[4] == "native")
        .then(|| Nv12Writer::new(size, size))
        .transpose()?;
    let mut encoder = if writer.is_some() {
        builder.native_input(PixelFormat::Nv12)
    } else {
        builder.srgb_input()
    }
    .create()?;
    if let Some(threads) = workers {
        encoder.set_conversion_threads(threads)?;
    }
    let mut samples = Vec::with_capacity(frames as usize);
    let mut retries = 0;
    let start = Instant::now();
    let mut last_progress = start;
    let mut slot = 0;
    let mut next_expected = 0;
    let mut max_missed = 0;
    while slot < frames {
        if rate > 0 {
            let due = start + Duration::from_secs_f64(slot as f64 / f64::from(fps));
            std::thread::sleep(due.saturating_duration_since(Instant::now()));
            slot = slot.max((start.elapsed().as_secs_f64() * f64::from(fps)) as u64);
            if slot >= frames {
                break;
            }
        }
        let attempt = Instant::now();
        let image = &inputs[samples.len() % 2];
        encoder.poll_native_packets()?;
        if let Some(writer) = &mut writer {
            match writer.convert(image) {
                Ok(surface) => encoder.push_native_frame_at_pts(slot, surface)?,
                Err(MacError::Timeout) => {
                    retries += 1;
                    ensure!(
                        last_progress.elapsed() < Duration::from_secs(5),
                        "encoder stalled"
                    );
                    if rate > 0 {
                        slot += 1;
                    } else {
                        std::thread::sleep(Duration::from_micros(100));
                    }
                    continue;
                }
                Err(e) => return Err(e.into()),
            }
        } else {
            encoder.push_packed_frame_at_pts(slot, image)?;
        }
        max_missed = max_missed.max(slot - next_expected);
        next_expected = slot + 1;
        let accepted = Instant::now();
        samples.push(timing::submission_latency(
            rate,
            last_progress,
            attempt,
            accepted,
        ));
        last_progress = accepted;
        slot += 1;
    }
    max_missed = max_missed.max(frames - next_expected);
    let stop = Instant::now();
    let report = encoder.finish_at_pts(frames)?;
    let finished = Instant::now();
    let finish = (finished - stop).as_secs_f64() * 1000.0;
    let n = samples.len();
    timing::validate_output(&report, n as u64)?;
    let (throughput, accepted_fps) = timing::frame_rates(n, frames, rate, finished - start);
    let accepted_fps = accepted_fps
        .map(|fps| format!("{fps:.2}"))
        .unwrap_or_default();
    samples.sort_unstable();
    println!(
        "path,encoder,accepted,missed,pool_retries,fps,p50_ms,p95_ms,finish_ms,max_consecutive_misses,preset,conversion_threads,accepted_fps"
    );
    println!(
        "{},{},{n},{},{retries},{throughput:.2},{:.3},{:.3},{finish:.2},{max_missed},{preset},{},{accepted_fps}",
        args[4],
        report.video_encoder,
        frames - n as u64,
        samples[n / 2].as_secs_f64() * 1000.0,
        samples[95 * n / 100].as_secs_f64() * 1000.0,
        report
            .effective_conversion_threads
            .map(|count| count.to_string())
            .unwrap_or_default()
    );
    Ok(())
}

#[cfg(any(target_os = "macos", test))]
mod timing {
    use snow_recording_export::StreamingEncoderReport;
    use std::time::{Duration, Instant};

    pub(super) fn validate_output(
        report: &StreamingEncoderReport,
        accepted: u64,
    ) -> anyhow::Result<()> {
        anyhow::ensure!(accepted > 0, "no frames accepted");
        // VideoToolbox can drop a submitted frame before it reaches the muxer.
        anyhow::ensure!(
            report.encoded_frames == accepted && report.video_packets == accepted,
            "{} frame count mismatch after drain: accepted {accepted}, submitted {}, muxed {}",
            report.video_encoder,
            report.encoded_frames,
            report.video_packets
        );
        Ok(())
    }

    pub(super) fn submission_latency(
        pacing_fps: u32,
        last_accepted: Instant,
        attempt: Instant,
        accepted: Instant,
    ) -> Duration {
        // Capacity runs immediately start the next frame and retry the same slot
        // until it succeeds. Paced runs drop timed-out slots and wait for a new one.
        let start = if pacing_fps == 0 {
            last_accepted
        } else {
            attempt
        };
        accepted - start
    }

    pub(super) fn frame_rates(
        accepted: usize,
        slots: u64,
        pacing_fps: u32,
        elapsed: Duration,
    ) -> (f64, Option<f64>) {
        let throughput = accepted as f64 / elapsed.as_secs_f64();
        let capture =
            (pacing_fps > 0).then(|| accepted as f64 * f64::from(pacing_fps) / slots as f64);
        (throughput, capture)
    }

    #[test]
    fn drain_requires_one_packet_per_accepted_frame() {
        let mut report = StreamingEncoderReport {
            encoded_frames: 9,
            video_packets: 8,
            ..Default::default()
        };
        assert!(validate_output(&report, 9).is_err());
        report.video_packets = 9;
        assert!(validate_output(&report, 9).is_ok());
        report.video_packets = 10;
        assert!(validate_output(&report, 9).is_err());
    }

    #[test]
    fn capacity_includes_retries_while_paced_slots_exclude_idle_time() {
        let previous = Instant::now();
        let attempt = previous + Duration::from_millis(15);
        let accepted = attempt + Duration::from_millis(2);
        assert_eq!(
            submission_latency(0, previous, attempt, accepted),
            Duration::from_millis(17)
        );
        assert_eq!(
            submission_latency(60, previous, attempt, accepted),
            Duration::from_millis(2)
        );
    }

    #[test]
    fn throughput_includes_drain_independently_of_capture_rate() {
        let elapsed = Duration::from_millis(200) + Duration::from_millis(300);
        assert_eq!(frame_rates(12, 12, 60, elapsed), (24.0, Some(60.0)));
        assert_eq!(frame_rates(9, 12, 60, elapsed), (18.0, Some(45.0)));
        assert_eq!(frame_rates(12, 12, 0, elapsed), (24.0, None));
    }
}

#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("Requires macOS and Metal.");
}
