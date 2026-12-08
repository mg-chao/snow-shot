//! Rate control for offline exports from a finalized MP4.
use super::{ClipExportPlan, ClipSource, VideoReader, check_cancel, media_error, source_start_us};
use crate::error::Result;
use crate::presets::{MIN_COMPACT_BIT_RATE, SourceVideoEncoding};
use crate::{ExportFormat, StreamingEncoderConfig};
use ffmpeg::Rescale;
use ffmpeg_next as ffmpeg;
use rayon::prelude::*;
use snow_core::cancellation::CancellationToken;
use snow_recording_model::{PlaybackSpeed, TrimRange};
use std::path::Path;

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
        let mut encoding = video.encoding(config, rate);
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

/// Start with the lowest budget and retry from the capture when fidelity requires it.
/// The normal compact rate is already bounded by the quality slider and the source rate.
pub(super) fn candidate_rates(normal: Option<usize>, search: bool) -> Vec<Option<usize>> {
    let Some(rate) = normal.filter(|_| search) else {
        return vec![normal];
    };
    let floor = rate.min(MIN_COMPACT_BIT_RATE);
    let mut rates = vec![
        Some((rate - rate / 4).max(floor)),
        Some((rate - rate / 10).max(floor)),
        normal,
    ];
    rates.dedup();
    rates
}

/// Compare every presented picture at its source timestamp, including the edges of
/// thin text and lines on a single picture held for the duration of a recording.
pub(super) fn meets_quality(
    source: &ClipSource,
    candidate: &Path,
    token: &CancellationToken,
    mut progress: impl FnMut(f32),
) -> Result<bool> {
    let output = ClipSource::open(candidate, Some(source.config.clone()))?;
    let mut reference = VideoReader::open(source.clone(), false)?;
    let mut encoded = VideoReader::open(output, false)?;
    let mut first = None;
    loop {
        match (reference.read_next(token)?, encoded.read_next(token)?) {
            (None, None) => return Ok(first.is_some()),
            (Some(a), Some(b)) => {
                // Until remux the candidate has a private movie clock. Compare the
                // same picture offsets on both clocks, allowing one source tick of rounding.
                let (a0, b0) = *first.get_or_insert((a, b));
                let elapsed = a
                    .checked_sub(a0)
                    .ok_or_else(|| media_error("source PTS overflow"))?;
                let candidate_elapsed = b
                    .checked_sub(b0)
                    .ok_or_else(|| media_error("candidate PTS overflow"))?;
                if elapsed
                    .abs_diff(candidate_elapsed.rescale(encoded.time_base, reference.time_base))
                    > 1
                {
                    return Err(media_error("compact video changed picture timing"));
                }
                reference.prepare_rgba()?;
                encoded.prepare_rgba()?;
                if !picture_meets_quality(
                    &reference.converted,
                    &encoded.converted,
                    source.config.video.quality,
                ) {
                    return Ok(false);
                }
                let us = source_start_us(elapsed, reference.time_base).max(0) as u64;
                progress(us.min(source.duration_us) as f32 / source.duration_us as f32);
            }
            _ => return Err(media_error("compact video changed picture count")),
        }
    }
}

fn picture_meets_quality(a: &ffmpeg::frame::Video, b: &ffmpeg::frame::Video, quality: u8) -> bool {
    let (width, height) = (a.width() as usize, a.height() as usize);
    if a.width() != b.width() || a.height() != b.height() || width == 0 || height == 0 {
        return false;
    }
    // At quality 80 allow a worst-picture RMS error of four 8-bit RGB levels,
    // and sixteen on edge samples. Higher slider values tighten both limits.
    let rms = 2.0 + f64::from(100 - quality.min(100)) / 10.0;
    let (src, out) = (a.data(0), b.data(0));
    let (src_stride, out_stride) = (a.stride(0), b.stride(0));
    let row_bytes = 4 * width;
    let (error, edge_error, edges) = (0..height)
        .into_par_iter()
        .with_min_len(32)
        .map(|y| {
            let (row, _) = src[y * src_stride..][..row_bytes].as_chunks::<4>();
            let (other, _) = out[y * out_stride..][..row_bytes].as_chunks::<4>();
            let (above, _) = src[y.saturating_sub(1) * src_stride..][..row_bytes].as_chunks::<4>();
            let mut left = &row[0];
            let (mut error, mut edge_error, mut edges) = (0u64, 0u64, 0u64);
            for ((pixel, encoded), upper) in row.iter().zip(other).zip(above) {
                let mut squared = 0;
                let mut edge = false;
                for c in 0..3 {
                    let delta = u64::from(pixel[c].abs_diff(encoded[c]));
                    squared += delta * delta;
                    edge |= pixel[c].abs_diff(left[c]) >= 24 || pixel[c].abs_diff(upper[c]) >= 24;
                }
                error += squared;
                if edge {
                    edge_error += squared;
                    edges += 3;
                }
                left = pixel;
            }
            (error, edge_error, edges)
        })
        .reduce(|| (0, 0, 0), |a, b| (a.0 + b.0, a.1 + b.1, a.2 + b.2));
    error as f64 <= width as f64 * height as f64 * 3.0 * rms * rms
        && edge_error as f64 <= edges as f64 * (4.0 * rms).powi(2)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn search_retries_only_distinct_rates_within_the_budget() {
        assert_eq!(
            candidate_rates(Some(2_000_000), true),
            [Some(1_500_000), Some(1_800_000), Some(2_000_000)]
        );
        assert_eq!(
            candidate_rates(Some(270_000), true),
            [Some(256_000), Some(270_000)]
        );
        assert_eq!(candidate_rates(Some(240_000), true), [Some(240_000)]);
        assert_eq!(candidate_rates(None, true), [None]);
        assert_eq!(candidate_rates(Some(2_000_000), false), [Some(2_000_000)]);
    }

    #[test]
    fn edge_damage_is_measured_separately_from_flat_background() {
        let picture = |edge: u8| {
            let mut image = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 128, 32);
            let stride = image.stride(0);
            for row in image.data_mut(0).chunks_exact_mut(stride) {
                row.fill(0);
                row[4 * 64..4 * 65].fill(edge);
                row[4 * 65..4 * 128].fill(240);
            }
            image
        };
        let reference = picture(240);
        assert!(picture_meets_quality(&reference, &reference, 100));
        let damaged = picture(211);
        assert!(!picture_meets_quality(&reference, &damaged, 80));
        assert!(picture_meets_quality(&reference, &damaged, 0));
    }

    #[test]
    fn a_single_held_picture_preserves_one_pixel_lines_between_sample_rows() {
        let mut reference = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 1920, 1080);
        reference.data_mut(0).fill(0);
        let blank = reference.clone();
        let stride = reference.stride(0);
        // Whole-frame RMS stays below four levels. Only the edge check rejects this loss.
        reference.data_mut(0)[2 * stride..2 * stride + 1920 * 4].fill(96);
        assert!(!picture_meets_quality(&reference, &blank, 80));
    }
}
