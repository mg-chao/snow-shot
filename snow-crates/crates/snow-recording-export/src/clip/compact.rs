//! Rate control for offline exports from a finalized MP4.
use super::{ClipExportPlan, ClipSource, check_cancel, media_error, source_start_us};
use crate::error::Result;
use crate::presets::SourceVideoEncoding;
use crate::{ExportFormat, StreamingEncoderConfig};
use ffmpeg_next as ffmpeg;
use snow_core::cancellation::CancellationToken;
use snow_recording_model::{PlaybackSpeed, TrimRange};

impl ClipExportPlan {
    pub(super) fn trim_encoding(
        &self,
        config: &StreamingEncoderConfig,
        token: &CancellationToken,
    ) -> Result<Option<SourceVideoEncoding>> {
        let source = &self.source;
        let Some(video) = &source.original_video else {
            return Ok(None);
        };
        if self.render_preset().is_none()
            || config.format != ExportFormat::Mp4
            || self.speed != PlaybackSpeed::default()
            || (config.width, config.height) != source.canvas()
            || config.fps != source.config.fps
            || config.codec != source.config.codec
            || config.video.quality != source.config.video.quality
        {
            return Ok(None);
        }
        let mut rate = video.bit_rate;
        // Keeping at least 95% of the timeline bounds a possible bitrate increase to
        // about 5%. Avoid a second demux of a long recording for a tiny end trim.
        if rate <= 0 || self.range.duration_us() < source.duration_us - source.duration_us / 20 {
            // A busy excerpt can need substantially more bits than the mostly idle
            // desktop around it. Retain the whole-track floor for cuts between I-frames.
            rate = rate.max(selected_video_rate(source, self.range, token)?.unwrap_or(0));
        }
        let mut encoding = video.compact_encoding(config, rate);
        // A trim can explicitly select another backend for the same codec.
        encoding.preferred_encoder = None;
        Ok(Some(encoding))
    }
}

fn selected_video_rate(
    source: &ClipSource,
    range: TrimRange,
    token: &CancellationToken,
) -> Result<Option<i64>> {
    let mut input = super::open_input(&source.path)?;
    let stream = input
        .streams()
        .best(ffmpeg::media::Type::Video)
        .ok_or_else(|| media_error("missing video track"))?;
    let (index, clock) = (stream.index(), stream.time_base());
    let start = i64::try_from(range.start_us).map_err(media_error)?;
    let end = i64::try_from(range.end_us).map_err(media_error)?;
    if start > 0 && input.seek(start, ..start).is_err() {
        return Ok(None);
    }
    let mut bytes = 0u64;
    loop {
        check_cancel(token)?;
        let mut packet = ffmpeg::Packet::empty();
        match packet.read(&mut input) {
            Ok(()) if packet.stream() == index => {}
            Ok(()) => continue,
            Err(ffmpeg::Error::Eof) => break,
            Err(err) => return Err(media_error(err)),
        }
        // Use presentation time to count reordered pictures. Decode time bounds
        // the scan, even when the next reference picture is presented after the cut.
        if packet
            .dts()
            .is_some_and(|dts| source_start_us(dts, clock) >= end)
        {
            break;
        }
        if packet
            .pts()
            .is_some_and(|pts| (start..end).contains(&source_start_us(pts, clock)))
        {
            bytes = bytes.saturating_add(packet.size() as u64);
        }
    }
    let bps = u128::from(bytes) * 8_000_000 / u128::from(range.duration_us());
    Ok(i64::try_from(bps).ok().filter(|&bps| bps > 0))
}
