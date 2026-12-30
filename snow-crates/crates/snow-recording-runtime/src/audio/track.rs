//! Placement observes every packet, while processing sees only accepted samples.
use super::{AUDIO_CHANNELS, AUDIO_SLOT_FRAMES, microphone::MicrophoneFilter};
use snow_audio_recorder::{
    AudioPacket,
    timeline::{ActivePcmSpan, PcmPlacement, PcmTimeline},
};
use std::{collections::VecDeque, ops::Range};

#[derive(Default)]
pub(super) struct LiveAudioTrack {
    timeline: PcmTimeline,
    pub written_until: u64,
    boundary_pending: bool,
    pub filter: Option<FilteredTrack>,
}

impl LiveAudioTrack {
    pub fn with_filter(filter: Option<MicrophoneFilter>) -> Self {
        Self {
            filter: filter.map(FilteredTrack::new),
            ..Self::default()
        }
    }

    pub fn place(
        &mut self,
        packet: &AudioPacket,
        span: ActivePcmSpan,
        writable: &Range<u64>,
    ) -> PcmPlacement {
        let placement = self.timeline.place(packet, span, writable);
        self.boundary_pending |= placement.starts_segment;
        placement
    }

    /// Never replace PCM already queued or emitted. Preserve a break through
    /// completely rejected packets and on either side of a partially kept one.
    pub fn accept(&mut self, start: u64, frames: u64, writable: &Range<u64>) -> Option<Range<u64>> {
        let first = start.max(writable.start).max(self.written_until);
        let end = start.saturating_add(frames);
        let last = end.min(writable.end);
        if first >= last {
            self.boundary_pending = true;
            return None;
        }
        let starts_segment = self.boundary_pending || first != start || first != self.written_until;
        self.written_until = last;
        self.boundary_pending = last != end;
        if let Some(filter) = &mut self.filter {
            filter.queue(first..last, starts_segment);
        }
        Some(first..last)
    }
}

/// Ranges are ordered and disjoint. A single range covers an uninterrupted
/// recording, even when many packets are queued behind a slow encoder.
pub(super) struct FilteredTrack {
    segments: VecDeque<Range<u64>>,
    filter: MicrophoneFilter,
}

impl FilteredTrack {
    fn new(filter: MicrophoneFilter) -> Self {
        Self {
            segments: VecDeque::new(),
            filter,
        }
    }

    fn queue(&mut self, frames: Range<u64>, starts_segment: bool) {
        if !starts_segment && let Some(last) = self.segments.back_mut() {
            debug_assert_eq!(last.end, frames.start);
            last.end = frames.end;
        } else {
            self.segments.push_back(frames);
        }
    }

    /// A pause or a device switch can fall inside a slot. Only use lookahead
    /// from the same continuous segment, leaving uncovered PCM exactly silent.
    pub fn process_slot(&mut self, start: u64, current: &mut [i16], next: &[i16]) {
        let channels = usize::from(AUDIO_CHANNELS);
        let end = start + (current.len() / channels) as u64;
        while let Some(segment) = self.segments.front_mut() {
            if segment.start >= end {
                break;
            }
            let first = (segment.start - start) as usize;
            let last = (segment.end.min(end) - start) as usize;
            let ahead = segment.end.saturating_sub(end).min(AUDIO_SLOT_FRAMES) as usize;
            self.filter.process(
                first,
                &mut current[first * channels..last * channels],
                &next[..next.len().min(ahead * channels)],
            );
            if segment.end > end {
                segment.start = end;
                break;
            }
            self.segments.pop_front();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_discard_separates_surviving_ranges_even_if_their_positions_touch() {
        let mut track = LiveAudioTrack::with_filter(MicrophoneFilter::new(
            crate::MicrophoneNoiseReduction::Low,
        ));
        let all = 0..u64::MAX;
        track.accept(0, 100, &all).unwrap();
        track.accept(100, 100, &all).unwrap();
        assert_eq!(track.accept(150, 100, &all).unwrap(), 200..250);
        assert!(track.accept(50, 100, &all).is_none());
        track.accept(250, 100, &all).unwrap();
        assert_eq!(track.accept(350, 100, &(0..400)).unwrap(), 350..400);
        track.accept(400, 100, &all).unwrap();
        track.accept(500, 100, &all).unwrap();
        assert_eq!(
            track.filter.unwrap().segments,
            [0..200, 200..250, 250..400, 400..600]
        );
    }
}
