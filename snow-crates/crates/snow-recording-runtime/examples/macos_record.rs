#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("This example requires macOS 15 or later.");
}
#[cfg(target_os = "macos")]
fn main() {
    use snow_macos::desktop::{DesktopConfig, DesktopTarget};
    use snow_recording_export::{ExportExecutionMode, VideoCodec};
    use snow_recording_runtime::macos::{NativeRecordingConfig, NativeRecordingSession};
    use std::time::{Duration, Instant};
    let mut arguments = std::env::args().skip(1);
    let path = arguments
        .next()
        .expect("usage: macos_record OUTPUT.mp4 [hevc] [system-audio] [separate] [effects] [pause] [microphone] [software|preferred]");
    let args: Vec<_> = arguments.collect();
    let worker = std::thread::spawn(
        move || -> Result<(), Box<dyn std::error::Error + Send + Sync>> {
            let mut capture = DesktopConfig::new(DesktopTarget::PrimaryDisplay);
            for arg in &args {
                match arg.as_str() {
                    "hevc" | "system-audio" | "separate" | "effects" | "pause" | "microphone"
                    | "software" | "preferred" => {}
                    _ => return Err(format!("Unknown recording option: {arg}").into()),
                }
            }
            if args.iter().any(|arg| arg == "separate") {
                capture.cursor = snow_media::CursorMode::Separate;
            }
            let audio = args
                .iter()
                .any(|arg| arg == "system-audio" || arg == "microphone")
                .then(|| {
                    let mut config = snow_audio_recorder::AudioStreamConfig::default();
                    config.system.enabled = args.iter().any(|arg| arg == "system-audio");
                    config.microphone.enabled = args.iter().any(|arg| arg == "microphone");
                    config
                });
            let config = NativeRecordingConfig {
                playback_source: false,
                animation_source: false,
                webcam: None,
                audio_mode: Default::default(),
                audio_bitrate_kbps: 160,
                format: snow_recording_export::ExportFormat::Mp4,
                loop_animated_images: false,
                video: Default::default(),
                effects: snow_recording_runtime::macos::NativeEffectsConfig {
                    clicks: args.iter().any(|arg| arg == "effects"),
                    trail: args.iter().any(|arg| arg == "effects"),
                    keyboard: None,
                    ..Default::default()
                },
                capture,
                output: snow_media::geometry::PixelSize::new(1280, 720)?,
                output_path: path.into(),
                fps: 30,
                codec: if args.iter().any(|arg| arg == "hevc") {
                    VideoCodec::H265
                } else {
                    VideoCodec::H264
                },
                execution: if args.iter().any(|arg| arg == "software") {
                    ExportExecutionMode::SoftwareOnly
                } else if args.iter().any(|arg| arg == "preferred") {
                    ExportExecutionMode::HardwarePreferred
                } else {
                    ExportExecutionMode::HardwareOnly
                },
                audio,
            };
            let mut recording = NativeRecordingSession::start(config)?;
            let begin = Instant::now();
            let mut paused = false;
            let mut resumed = false;
            while begin.elapsed() < Duration::from_secs(3) {
                if args.iter().any(|arg| arg == "pause") {
                    if !paused && begin.elapsed() >= Duration::from_secs(1) {
                        recording.pause();
                        paused = true;
                    }
                    if !resumed && begin.elapsed() >= Duration::from_millis(1500) {
                        recording.resume();
                        resumed = true;
                    }
                }
                recording.step(Duration::from_millis(20))?;
                if paused && !resumed {
                    std::thread::sleep(Duration::from_millis(5));
                }
            }
            let report = recording.finish()?;
            println!(
                "encoder={} encoded_frames={} cpu_readbacks={} configuration_changes={} interruptions={}",
                report.encoder.video_encoder,
                report.encoder.encoded_frames,
                report.cpu_readbacks,
                report.geometry_changes.len(),
                report.interruptions.len()
            );
            Ok(())
        },
    );
    snow_macos::run_loop::drive_until(|| worker.is_finished());
    if let Err(error) = worker.join().expect("recording worker panicked") {
        eprintln!("{error}");
        std::process::exit(1);
    }
}
