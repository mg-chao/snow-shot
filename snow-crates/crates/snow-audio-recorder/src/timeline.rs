use std::ops::Range;
use std::time::{Duration, Instant};

use crate::packet::AudioPacket;

/// A range of source PCM frames admitted to the active recording timeline.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ActivePcmSpan {
    /// Adjacent timeline frames may belong to different active recording intervals.
    pub interval_index: usize,
    pub source_start_frame: u64,
    pub frames: u64,
    pub timeline_start_frame: u64,
}

/// Clips PCM at precise recording-clock boundaries, reusing the caller's scratch space.
/// Sample instants belong to half-open active intervals; paused samples are never admitted.
pub fn admit_active_pcm(
    clock: &snow_core::recording_clock::RecordingClock,
    started_at: Instant,
    frames: u64,
    sample_rate: u32,
    spans: &mut Vec<ActivePcmSpan>,
) {
    spans.clear();
    if frames == 0 || sample_rate == 0 {
        return;
    }
    let duration = |frames: u64| {
        Duration::from_nanos(
            (u128::from(frames) * 1_000_000_000 / u128::from(sample_rate)).min(u128::from(u64::MAX))
                as u64,
        )
    };
    let Some(end) = started_at.checked_add(duration(frames)) else {
        return;
    };
    clock.visit_active_spans(started_at, end, |span| {
        let frame_at = |at: Instant| {
            (at.saturating_duration_since(started_at).as_nanos() * u128::from(sample_rate))
                .div_ceil(1_000_000_000)
                .min(u128::from(frames)) as u64
        };
        let first = frame_at(span.start);
        let last = frame_at(span.end);
        if first < last {
            let within_span =
                duration(first).saturating_sub(span.start.saturating_duration_since(started_at));
            spans.push(ActivePcmSpan {
                interval_index: span.interval_index,
                source_start_frame: first,
                frames: last - first,
                timeline_start_frame: duration_to_frames_round(
                    span.timeline_start.saturating_add(within_span),
                    sample_rate,
                ),
            });
        }
    });
}

const CLOCK_TOLERANCE_MS: u64 = 5;
const CLOCK_RESET_MS: u64 = 50;

/// Tracks the expected position of the next contiguous packet for one source.
/// The sink still owns the samples it has accepted and its writable time range.
#[derive(Default)]
pub struct PcmTimeline {
    next_frame: Option<u64>,
    interval_index: usize,
    sequence: u64,
}

impl PcmTimeline {
    /// Place an admitted span, using capture time as a clock observation only
    /// when the backend could establish it. Control events can overtake queued
    /// packets. Use the capture interval and packet order for both placement and
    /// stateful processing, even when the output frames happen to be adjacent.
    pub fn place(
        &mut self,
        packet: &AudioPacket,
        span: ActivePcmSpan,
        writable: &Range<u64>,
    ) -> PcmPlacement {
        let sequence = packet.metadata.sequence;
        let skipped =
            self.sequence != 0 && sequence != 0 && sequence != self.sequence.wrapping_add(1);
        let starts_segment =
            packet.metadata.discontinuity || span.interval_index != self.interval_index || skipped;
        self.interval_index = span.interval_index;
        self.sequence = sequence;
        // A partial packet has an exact clock boundary. Don't slew it or use
        // it to predict the next timestamp. Its retained samples can still
        // continue the same segment, e.g. a packet clipped at Stop.
        let whole_packet = !packet.metadata.clipped_at_stop
            && span.source_start_frame == 0
            && span.frames == u64::from(packet.frames);
        let expected = self.next_frame.filter(|_| whole_packet && !starts_segment);
        let observed = span.timeline_start_frame;
        let trusted = !packet.metadata.capture_time_estimated;
        let frames_per_second = u64::from(packet.format.sample_rate);
        let clock_reset = expected.is_some_and(|next| {
            trusted && next.abs_diff(observed) > frames_per_second * CLOCK_RESET_MS / 1_000
        });
        let start_frame = expected
            .filter(|next| {
                !clock_reset && (writable.contains(next) || !writable.contains(&observed))
            })
            .unwrap_or(observed);
        let error_frames = start_frame.abs_diff(observed);
        let tolerance = frames_per_second * CLOCK_TOLERANCE_MS / 1_000;
        // Slew by at most 0.1% of the block, with one frame of resolution for short blocks.
        let output_frames = if expected == Some(start_frame)
            && trusted
            && span.frames >= 3
            && error_frames > tolerance
        {
            let adjustment = (span.frames / 1_000).max(1).min(error_frames - tolerance);
            if observed > start_frame {
                span.frames + adjustment
            } else {
                span.frames - adjustment
            }
        } else {
            span.frames
        };
        self.next_frame = whole_packet.then(|| start_frame.saturating_add(output_frames));
        PcmPlacement {
            starts_segment: starts_segment || clock_reset,
            start_frame,
            span,
            output_frames,
        }
    }
}

pub struct PcmPlacement {
    /// Capture continuity broke before this span. A sink can discover further
    /// breaks when discarding overlapping, late or out-of-range samples.
    pub starts_segment: bool,
    pub start_frame: u64,
    span: ActivePcmSpan,
    output_frames: u64,
}

impl PcmPlacement {
    /// The sink can take ownership of the packet buffer without slicing or interpolating.
    pub fn uses_whole_buffer(&self, packet: &AudioPacket) -> bool {
        self.span.source_start_frame == 0
            && self.span.frames == u64::from(packet.frames)
            && self.output_frames == self.span.frames
    }

    pub fn samples<'a>(&self, packet: &'a AudioPacket, scratch: &'a mut Vec<i16>) -> &'a [i16] {
        let channels = usize::from(packet.format.channels);
        let start = self.span.source_start_frame as usize * channels;
        let end = start + self.span.frames as usize * channels;
        let samples = &packet.data[start..end];
        if self.output_frames == self.span.frames {
            return samples;
        }
        interpolate_pcm(samples, channels, self.output_frames as usize, scratch)
    }
}

/// Resample one whole PCM span at the rate selected by the recording clock.
fn interpolate_pcm<'a>(
    samples: &'a [i16],
    channels: usize,
    output_frames: usize,
    scratch: &'a mut Vec<i16>,
) -> &'a [i16] {
    let last_input = samples.len() / channels - 1;
    let last_output = output_frames - 1;
    let denominator = last_output as i64;
    scratch.clear();
    scratch.reserve(output_frames * channels);
    scratch.extend_from_slice(&samples[..channels]);

    // Walk the input at last_input / last_output frames per output frame.
    // Carry the fractional part so the sample loop needs no position division.
    let whole_step = last_input / last_output;
    let fraction_step = (last_input % last_output) as i64;
    let mut input_frame = 0;
    let mut fraction = 0;
    for _ in 1..last_output {
        input_frame += whole_step;
        fraction += fraction_step;
        if fraction >= denominator {
            input_frame += 1;
            fraction -= denominator;
        }
        let first = input_frame * channels;
        let second = first + channels;
        for channel in 0..channels {
            let a = i64::from(samples[first + channel]);
            let b = i64::from(samples[second + channel]);
            scratch.push(((a * (denominator - fraction) + b * fraction) / denominator) as i16);
        }
    }
    scratch.extend_from_slice(&samples[last_input * channels..]);
    scratch
}

/// Convert a duration into sample frames with symmetric rounding.
pub fn duration_to_frames_round(duration: Duration, sample_rate_hz: u32) -> u64 {
    let nanos = duration.as_nanos();
    let scaled = nanos.saturating_mul(u128::from(sample_rate_hz.max(1)));
    let rounded = scaled.saturating_add(500_000_000) / 1_000_000_000;
    rounded.min(u64::MAX as u128) as u64
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::format::AudioFormat;
    use crate::packet::{AudioPacketMetadata, AudioSourceKind};

    #[test]
    fn capture_boundaries_reanchor_despite_small_gaps_or_estimated_timestamps() {
        for (interval_index, sequence, discontinuity, breaks) in [
            (0, 2, false, false),
            (1, 2, false, true),
            (0, 3, false, true),
            (0, 1, false, true),
            (0, 2, true, true),
        ] {
            let mut pcm = packet(480);
            let mut timeline = PcmTimeline::default();
            let mut span = ActivePcmSpan {
                interval_index: 0,
                source_start_frame: 0,
                frames: 480,
                timeline_start_frame: 0,
            };
            pcm.metadata.sequence = 1;
            timeline.place(&pcm, span, &(0..2_000));
            pcm.metadata.sequence = sequence;
            pcm.metadata.discontinuity = discontinuity;
            pcm.metadata.capture_time_estimated = true;
            span.interval_index = interval_index;
            span.timeline_start_frame = 960;
            let placement = timeline.place(&pcm, span, &(0..2_000));
            assert_eq!(placement.starts_segment, breaks);
            assert_eq!(placement.start_frame, if breaks { 960 } else { 480 });
        }
    }

    #[test]
    fn clock_correction_interpolates_each_channel_and_preserves_endpoints() {
        let samples = [-1000, 900, 0, 100, 1000, -700, 2000, -1500];
        let mut packet = packet(4);
        packet.data.copy_from_slice(&samples);
        let mut timeline = PcmTimeline {
            next_frame: Some(1_000),
            ..Default::default()
        };
        let mut span = ActivePcmSpan {
            interval_index: 0,
            source_start_frame: 0,
            frames: 4,
            timeline_start_frame: 1_241,
        };
        let mut scratch = Vec::new();
        let placement = timeline.place(&packet, span, &(0..u64::MAX));
        let expanded = placement.samples(&packet, &mut scratch);
        assert_eq!(
            expanded,
            &[-1000, 900, -250, 300, 500, -300, 1250, -900, 2000, -1500]
        );
        let scratch_ptr = scratch.as_ptr();
        span.timeline_start_frame = 764;
        let placement = timeline.place(&packet, span, &(0..u64::MAX));
        let compressed = placement.samples(&packet, &mut scratch);
        assert_eq!(compressed, &[-1000, 900, 500, -300, 2000, -1500]);
        assert_eq!(compressed.as_ptr(), scratch_ptr);

        span.timeline_start_frame = 1_248;
        let placement = timeline.place(&packet, span, &(0..u64::MAX));
        let unchanged = placement.samples(&packet, &mut scratch);
        assert_eq!(unchanged.as_ptr(), packet.data.as_ptr());
    }

    #[test]
    fn clock_correction_matches_general_interpolation_sample_for_sample() {
        let mut scratch = Vec::new();
        for frames in [3, 4, 7, 480, 960] {
            for channels in [1, 2, 6] {
                let samples: Vec<i16> = (0..frames * channels)
                    .map(|sample| (sample as u16).wrapping_mul(13_577) as i16)
                    .collect();
                for output_frames in [frames + 1, frames - 1, frames * 2, (frames / 2).max(2)] {
                    let output = interpolate_pcm(&samples, channels, output_frames, &mut scratch);
                    assert_eq!(output.len(), output_frames * channels);
                    let denominator = output_frames - 1;
                    for (frame, actual) in output.chunks_exact(channels).enumerate() {
                        let position = frame * (frames - 1);
                        let left = position / denominator;
                        let right = (left + 1).min(frames - 1);
                        let fraction = position % denominator;
                        for (channel, &sample) in actual.iter().enumerate() {
                            let a = i64::from(samples[left * channels + channel]);
                            let b = i64::from(samples[right * channels + channel]);
                            let expected = (a * (denominator - fraction) as i64
                                + b * fraction as i64)
                                / denominator as i64;
                            assert_eq!(sample, expected as i16);
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn pcm_timeline_bounds_drift_over_two_virtual_hours() {
        for frames in [480u32, 4_800, 19_200] {
            let packet = packet(frames);
            let frames = u64::from(frames);
            for rate_ppm in [999_900, 1_000_100] {
                let mut timeline = PcmTimeline::default();
                let mut end_frame = 0;
                for sample in (0..2 * 60 * 60 * 48_000u64).step_by(frames as usize) {
                    let observed = (sample * rate_ppm + 500_000) / 1_000_000;
                    let span = ActivePcmSpan {
                        interval_index: 0,
                        source_start_frame: 0,
                        frames,
                        timeline_start_frame: observed,
                    };
                    let writable = observed.saturating_sub(4_800)..observed + 5_760;
                    let placement = timeline.place(&packet, span, &writable);
                    assert_eq!(placement.start_frame, end_frame);
                    // 5 ms tolerance plus the drift accumulated in this block.
                    assert!(end_frame.abs_diff(observed) <= 240 + frames.div_ceil(10_000));
                    end_frame += placement.output_frames;
                }
            }
        }
    }

    #[test]
    fn pcm_timeline_reanchors_when_only_the_observation_is_writable() {
        let mut packet = packet(480);
        let writable = 191_995_200..192_006_240;
        let span = ActivePcmSpan {
            interval_index: 0,
            source_start_frame: 0,
            frames: 480,
            timeline_start_frame: 192_000_000,
        };
        for estimated in [false, true] {
            packet.metadata.capture_time_estimated = estimated;
            for expected in [191_990_400, 192_009_600] {
                let mut timeline = PcmTimeline {
                    next_frame: Some(expected),
                    ..Default::default()
                };
                let placement = timeline.place(&packet, span, &writable);
                assert_eq!(placement.start_frame, span.timeline_start_frame);
                assert_eq!(placement.output_frames, span.frames);
                assert_eq!(timeline.next_frame, Some(192_000_480));
            }
        }
    }

    #[test]
    fn pcm_timeline_clipped_span_clears_continuity() {
        let packet = packet(480);
        let span = ActivePcmSpan {
            interval_index: 0,
            source_start_frame: 240,
            frames: 240,
            timeline_start_frame: 2_000,
        };
        let mut timeline = PcmTimeline {
            next_frame: Some(1_000),
            ..Default::default()
        };
        let placement = timeline.place(&packet, span, &(0..u64::MAX));
        assert_eq!(placement.start_frame, span.timeline_start_frame);
        assert_eq!(placement.output_frames, span.frames);
        assert_eq!(timeline.next_frame, None);
    }

    #[test]
    fn stop_clipped_packet_uses_capture_position_even_if_every_sample_fits() {
        let origin = Instant::now();
        for stop_offset in [Duration::from_millis(25), Duration::from_micros(29_990)] {
            let stop = origin + stop_offset;
            let clock = snow_core::recording_clock::RecordingClock::new(origin);
            clock.controller().mark_pause(stop);
            let mut tail = packet(480);
            tail.metadata
                .set_timing(Some(origin + Duration::from_millis(30)), None);
            assert!(tail.truncate_at(stop));
            let expected_frames = if stop_offset == Duration::from_millis(25) {
                240
            } else {
                480
            };
            assert_eq!(tail.frames, expected_frames);

            let mut spans = Vec::new();
            admit_active_pcm(
                &clock,
                tail.start_capture_time().unwrap(),
                u64::from(tail.frames),
                tail.format.sample_rate,
                &mut spans,
            );
            assert_eq!(spans.len(), 1);
            assert_eq!(spans[0].frames, u64::from(expected_frames));
            let mut timeline = PcmTimeline {
                next_frame: Some(864),
                ..Default::default()
            };
            let placement = timeline.place(&tail, spans[0], &(0..u64::MAX));
            assert_eq!(placement.start_frame, 960);
            assert_eq!(placement.output_frames, u64::from(expected_frames));
            assert_eq!(timeline.next_frame, None);
            assert!(!tail.metadata.discontinuity);
        }
    }

    #[test]
    fn active_pcm_maps_multiple_boundaries_to_exact_source_and_output_frames() {
        let start = Instant::now();
        let clock = snow_core::recording_clock::RecordingClock::new(start);
        let controller = clock.controller();
        controller.mark_pause(start);
        controller.mark_resume(start + Duration::from_millis(5));
        controller.mark_pause(start + Duration::from_millis(15));
        controller.mark_resume(start + Duration::from_millis(25));
        controller.mark_pause(start + Duration::from_millis(35));
        let mut spans = Vec::with_capacity(2);
        admit_active_pcm(&clock, start, 1_920, 48_000, &mut spans);
        assert_eq!(
            spans,
            [
                ActivePcmSpan {
                    interval_index: 1,
                    source_start_frame: 240,
                    frames: 480,
                    timeline_start_frame: 0,
                },
                ActivePcmSpan {
                    interval_index: 2,
                    source_start_frame: 1_200,
                    frames: 480,
                    timeline_start_frame: 480,
                },
            ]
        );
        let capacity = spans.capacity();
        admit_active_pcm(
            &clock,
            start + Duration::from_millis(40),
            960,
            48_000,
            &mut spans,
        );
        assert!(spans.is_empty());
        assert_eq!(spans.capacity(), capacity);
    }

    #[test]
    fn active_pcm_uses_half_open_subsample_pause_boundaries() {
        let start = Instant::now();
        let clock = snow_core::recording_clock::RecordingClock::new(start);
        let controller = clock.controller();
        controller.mark_pause(start);
        controller.mark_resume(start + Duration::from_micros(2_501));
        controller.mark_pause(start + Duration::from_micros(7_501));
        let mut spans = Vec::new();
        admit_active_pcm(&clock, start, 480, 48_000, &mut spans);
        assert_eq!(
            spans,
            [ActivePcmSpan {
                interval_index: 1,
                source_start_frame: 121,
                frames: 240,
                timeline_start_frame: 1,
            }]
        );
    }

    fn packet(frames: u32) -> AudioPacket {
        let format = AudioFormat::new(48_000, 2);
        let samples = format
            .samples_for_frames(frames)
            .expect("test format should be valid");
        AudioPacket {
            source: AudioSourceKind::System,
            format,
            frames,
            data: vec![0; samples],
            metadata: AudioPacketMetadata::default(),
        }
    }

    #[test]
    fn trusted_clock_jump_reanchors_whole_packets_without_stretching() {
        let mut packet = packet(480);
        for (estimated, discontinuity, expected) in [
            (false, false, 4_800),
            (true, false, 480),
            (true, true, 4_800),
        ] {
            packet.metadata.capture_time_estimated = estimated;
            packet.metadata.discontinuity = discontinuity;
            let mut timeline = PcmTimeline {
                next_frame: Some(480),
                ..Default::default()
            };
            let span = ActivePcmSpan {
                interval_index: 0,
                source_start_frame: 0,
                frames: 480,
                timeline_start_frame: 4_800,
            };
            let placement = timeline.place(&packet, span, &(0..9_600));
            assert_eq!(placement.start_frame, expected);
            assert_eq!(placement.output_frames, span.frames);
            assert_eq!(timeline.next_frame, Some(expected + span.frames));
        }
    }
}
