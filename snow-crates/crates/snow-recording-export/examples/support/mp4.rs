//! Open MP4 benchmark fixtures with their recorded codec, independent of the export target.
use anyhow::{Context, Result, bail};
use ffmpeg_next as ffmpeg;
use snow_recording_export::{StreamingEncoderConfig, VideoCodec, clip::ClipSource};
use std::path::Path;

pub(super) fn video_parameters(path: &Path) -> Result<ffmpeg::codec::Parameters> {
    snow_recording_export::ffmpeg_util::ensure_ffmpeg_initialized()?;
    let input = ffmpeg::format::input(path)?;
    let video = input
        .streams()
        .best(ffmpeg::media::Type::Video)
        .context("MP4 has no video track")?;
    Ok(video.parameters())
}

pub(super) fn open_source(mut config: StreamingEncoderConfig) -> Result<ClipSource> {
    let path = config.output_path.clone();
    // ClipSource uses the capture codec for both color metadata and source reuse.
    config.codec = match video_parameters(&path)?.id() {
        ffmpeg::codec::Id::H264 => VideoCodec::H264,
        ffmpeg::codec::Id::HEVC => VideoCodec::H265,
        other => bail!("unsupported source codec {other:?}"),
    };
    Ok(ClipSource::open(&path, config)?)
}
