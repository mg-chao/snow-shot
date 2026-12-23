//! ScreenCaptureKit capacity test for a controlled window, without audio or input hooks.
//! Usage: animation_window_benchmark WINDOW_ID OUTPUT WIDTH HEIGHT FPS SECONDS
//! FPS requests the same rate for ScreenCaptureKit and the output schedule.
//! The window and display can deliver fewer distinct pictures.
#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("This example requires macOS.");
}

#[cfg(target_os = "macos")]
fn main() -> anyhow::Result<()> {
    use snow_recording_runtime::macos::NativeRecordingSession;
    use std::time::{Duration, Instant};

    anyhow::ensure!(!cfg!(debug_assertions), "use a performance Release build");
    let args: Vec<_> = std::env::args().skip(1).collect();
    let (capture, config, duration) = benchmark::parse_args(&args)?;
    let worker = std::thread::spawn(move || -> anyhow::Result<()> {
        let requested_fps = config.fps;
        let mut recording = NativeRecordingSession::start(capture, config)?;
        let start = Instant::now();
        while start.elapsed() < duration {
            recording.step(Duration::from_millis(20))?;
        }
        let elapsed = start.elapsed().as_secs_f64();
        let stop = Instant::now();
        let report = recording.finish()?;
        let stop_ms = stop.elapsed().as_secs_f64() * 1000.;
        println!("seconds,encoded,coalesced,readbacks,stop_ms,interruptions,requested_fps");
        println!(
            "{elapsed:.4},{},{},{},{stop_ms:.2},{},{requested_fps}",
            report.encoder.encoded_frames,
            report.encoder.coalesced_frames,
            report.cpu_readbacks,
            report.interruptions
        );
        Ok(())
    });
    snow_macos::run_loop::drive_until(|| worker.is_finished());
    worker.join().expect("recording worker panicked")
}

#[cfg(target_os = "macos")]
mod benchmark {
    use anyhow::{Result, bail};
    use snow_macos::desktop::{DesktopConfig, DesktopTarget, WindowId};
    use snow_media::{CursorMode, geometry::PixelSize};
    use snow_recording_export::{ExportExecutionMode, ExportFormat, VideoCodec};
    use snow_recording_model::{VideoEncodeConfig, VideoEncodingSpeed};
    use snow_recording_runtime::macos::NativeRecordingConfig;
    use std::{path::PathBuf, time::Duration};

    pub(super) fn parse_args(
        args: &[String],
    ) -> Result<(DesktopConfig, NativeRecordingConfig, Duration)> {
        let [window_id, output, width, height, fps, seconds] = args else {
            bail!("supply WINDOW_ID OUTPUT WIDTH HEIGHT FPS SECONDS");
        };
        let output_path = PathBuf::from(output);
        let format = match output_path.extension().and_then(|s| s.to_str()) {
            Some("gif") => ExportFormat::Gif,
            Some("apng") => ExportFormat::Apng,
            Some("webp") => ExportFormat::Webp,
            _ => bail!("expected gif, apng or webp"),
        };
        let fps = fps.parse()?;
        let mut capture = DesktopConfig::new(DesktopTarget::Window(WindowId(window_id.parse()?)));
        capture.cursor = CursorMode::Hidden;
        capture.fps = fps;
        let config = NativeRecordingConfig {
            playback_source: false,
            animation_source: false,
            webcam: None,
            audio_mode: Default::default(),
            audio_bitrate_kbps: 160,
            format,
            loop_animated_images: true,
            video: VideoEncodeConfig {
                quality: 80,
                speed: VideoEncodingSpeed::VeryFast,
            },
            effects: Default::default(),
            output: PixelSize::new(width.parse()?, height.parse()?)?,
            output_path,
            fps,
            codec: VideoCodec::H264,
            execution: ExportExecutionMode::SoftwareOnly,
            audio: None,
        };
        Ok((capture, config, Duration::from_secs(seconds.parse()?)))
    }

    #[test]
    fn requested_rate_drives_both_window_capture_and_output() {
        for fps in [10, 120] {
            let args = ["42", "test.apng", "640", "360", &fps.to_string(), "5"].map(str::to_owned);
            let (capture, config, _) = parse_args(&args).unwrap();
            assert_eq!(capture.fps, fps);
            assert_eq!(config.fps, fps);
        }
    }
}
