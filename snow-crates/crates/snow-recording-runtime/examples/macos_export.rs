//! Export a finalized MP4 with a playback bar with the same clip pipeline as the app.
use snow_recording_export::{
    ExportExecutionMode, ExportFormat, StreamingEncoderConfig, VideoCodec,
    clip::{ClipExportOptions, ClipExportTarget, ClipSource},
};
use std::path::Path;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    if !(2..=4).contains(&args.len()) {
        return Err("usage: macos_export INPUT.mp4 OUTPUT [hevc|h264|gif|apng|webp] [FPS]".into());
    }
    let profile = StreamingEncoderConfig::mp4(
        args[0].clone().into(),
        0,
        0,
        args.get(3).map_or(Ok(30), |fps| fps.parse())?,
    );
    let source = ClipSource::open(Path::new(&args[0]), profile)?;
    let config = &source.config;
    let mut options = ClipExportOptions {
        playback_overlay: snow_recording_model::PlaybackOverlay::ProgressBar {
            rgba: [22, 119, 255, 255],
            height: 12,
        },
        ..Default::default()
    };
    if let Some(choice) = args.get(2) {
        let (format, codec) = match choice.as_str() {
            "hevc" => (ExportFormat::Mp4, VideoCodec::H265),
            "h264" => (ExportFormat::Mp4, VideoCodec::H264),
            "gif" => (ExportFormat::Gif, config.codec),
            "apng" => (ExportFormat::Apng, config.codec),
            "webp" => (ExportFormat::Webp, config.codec),
            _ => return Err("unknown export format".into()),
        };
        options.target = Some(ClipExportTarget {
            format,
            codec,
            maximum_size: source.canvas(),
            fps: config.fps,
            video: config.video,
            hardware: config.execution_mode != ExportExecutionMode::SoftwareOnly,
            loop_images: config.loop_animated_images,
            audio_bitrate_kbps: config.audio.first().map_or(160, |track| track.bitrate_kbps),
        });
    }
    source.export_with_options(
        source.range(0, source.frame_count())?,
        &options,
        Path::new(&args[1]),
        &Default::default(),
        |_| {},
    )?;
    Ok(())
}
