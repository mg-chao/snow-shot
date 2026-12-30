use super::{
    AUDIO_CHANNELS, AUDIO_FORMAT, AUDIO_SAMPLE_RATE, AUDIO_SLOT_FRAMES, AUDIO_SLOT_MS,
    RecordingAudioConfig, RecordingAudioMode, SLOT_SAMPLES, microphone::MicrophoneFilter,
    track::LiveAudioTrack,
};
use crate::error::Result;
use snow_audio_recorder::{
    AudioEvent, AudioPacket, AudioSourceKind,
    timeline::{ActivePcmSpan, admit_active_pcm, duration_to_frames_round},
};
use snow_core::recording_clock::RecordingClock;
use snow_recording_export::StreamingEncoder;
use std::{
    borrow::Cow,
    collections::BTreeMap,
    ops::Range,
    time::{Duration, Instant},
};

#[cfg(test)]
mod microphone_tests;
#[cfg(test)]
mod tests;

static SILENT_AUDIO_SLOT: [i16; SLOT_SAMPLES] = [0; SLOT_SAMPLES];
const AUDIO_FUTURE_TOLERANCE_MS: u64 = 100;

#[derive(Default)]
struct AudioMixSlot {
    system: Option<Vec<i16>>,
    microphone: Option<Vec<i16>>,
}

impl AudioMixSlot {
    fn track(&mut self, source: AudioSourceKind) -> &mut Option<Vec<i16>> {
        match source {
            AudioSourceKind::System => &mut self.system,
            AudioSourceKind::Microphone => &mut self.microphone,
        }
    }

    fn into_mixed(self) -> Option<Vec<i16>> {
        match (self.system, self.microphone) {
            (Some(mut system), Some(microphone)) => {
                for (sample, other) in system.iter_mut().zip(microphone) {
                    *sample = sample.saturating_add(other);
                }
                Some(system)
            }
            (system, microphone) => system.or(microphone),
        }
    }
}

pub struct LiveAudioMixer {
    config: RecordingAudioConfig,
    next_slot: u64,
    slots: BTreeMap<u64, AudioMixSlot>,
    pub(crate) dropped_frames: u64,
    system: LiveAudioTrack,
    microphone: LiveAudioTrack,
    active_spans: Vec<ActivePcmSpan>,
    corrected_samples: Vec<i16>,
}

impl LiveAudioMixer {
    pub fn new(config: RecordingAudioConfig) -> Self {
        let filter = if config.microphone {
            MicrophoneFilter::new(config.noise_reduction)
        } else {
            None
        };
        Self {
            config,
            next_slot: 0,
            slots: BTreeMap::new(),
            dropped_frames: 0,
            system: LiveAudioTrack::default(),
            microphone: LiveAudioTrack::with_filter(filter),
            active_spans: Vec::new(),
            corrected_samples: Vec::new(),
        }
    }

    pub(crate) fn push_event(&mut self, event: AudioEvent, clock: &RecordingClock) {
        // Priority notifications can overtake older packets. Only ordered
        // packet metadata and the recording clock can locate a boundary.
        if let AudioEvent::Packet(packet) = event {
            self.insert_packet(packet, clock);
        }
    }

    fn insert_packet(&mut self, packet: AudioPacket, clock: &RecordingClock) {
        self.insert_packet_at(packet, clock, Instant::now());
    }

    pub fn insert_packet_at(
        &mut self,
        mut packet: AudioPacket,
        clock: &RecordingClock,
        now: Instant,
    ) {
        if packet.frames == 0
            || packet.format != AUDIO_FORMAT
            || packet.data.len() != packet.frames as usize * usize::from(AUDIO_CHANNELS)
        {
            return;
        }
        let enabled = match packet.source {
            AudioSourceKind::System => self.config.system,
            AudioSourceKind::Microphone => self.config.microphone,
        };
        if !enabled {
            return;
        }
        let Some(started_at) = packet.start_capture_time() else {
            return;
        };
        admit_active_pcm(
            clock,
            started_at,
            u64::from(packet.frames),
            AUDIO_SAMPLE_RATE,
            &mut self.active_spans,
        );
        if self.active_spans.is_empty() {
            return;
        }
        let writable = self.writable_audio_frames(clock.active_elapsed_duration(now));
        let mut scratch = std::mem::take(&mut self.corrected_samples);
        for index in 0..self.active_spans.len() {
            let span = self.active_spans[index];
            let track = match packet.source {
                AudioSourceKind::System => &mut self.system,
                AudioSourceKind::Microphone => &mut self.microphone,
            };
            let placement = track.place(&packet, span, &writable);
            let pcm = if placement.uses_whole_buffer(&packet) {
                Cow::Owned(std::mem::take(&mut packet.data))
            } else {
                Cow::Borrowed(placement.samples(&packet, &mut scratch))
            };
            self.queue_pcm(packet.source, placement.start_frame, pcm, &writable);
        }
        self.corrected_samples = scratch;
    }

    fn writable_audio_frames(&self, active_elapsed: Duration) -> Range<u64> {
        // The recording worker drains captured audio before emitting it. Overlay rendering
        // or video encoding can stall that worker, leaving next_slot behind valid queued
        // packets. Bound future timestamps against the recording clock, not encoder progress.
        let maximum_slot = (duration_to_frames_round(active_elapsed, AUDIO_SAMPLE_RATE)
            / AUDIO_SLOT_FRAMES)
            .saturating_add(AUDIO_FUTURE_TOLERANCE_MS.div_ceil(AUDIO_SLOT_MS))
            .saturating_add(2);
        self.next_slot.saturating_mul(AUDIO_SLOT_FRAMES)
            ..maximum_slot
                .saturating_add(1)
                .saturating_mul(AUDIO_SLOT_FRAMES)
    }

    #[cfg(test)]
    pub(crate) fn insert_samples(
        &mut self,
        source: AudioSourceKind,
        start_frame: u64,
        data: &[i16],
        writable: &Range<u64>,
    ) {
        self.queue_pcm(source, start_frame, Cow::Borrowed(data), writable);
    }

    fn queue_pcm(
        &mut self,
        source: AudioSourceKind,
        start_frame: u64,
        data: Cow<'_, [i16]>,
        writable: &Range<u64>,
    ) {
        let channels = usize::from(AUDIO_CHANNELS);
        let frames = (data.len() / channels) as u64;
        let track = match source {
            AudioSourceKind::System => &mut self.system,
            AudioSourceKind::Microphone => &mut self.microphone,
        };
        let Some(accepted) = track.accept(start_frame, frames, writable) else {
            self.dropped_frames = self.dropped_frames.saturating_add(frames);
            return;
        };
        let mut frame = accepted.start;
        let end = accepted.end;
        self.dropped_frames = self.dropped_frames.saturating_add(frames - (end - frame));
        // The common 10 ms packet already owns precisely the storage the
        // slot needs. An aligned, fully accepted packet cannot overlap it.
        if frames == AUDIO_SLOT_FRAMES
            && end - frame == frames
            && frame.is_multiple_of(AUDIO_SLOT_FRAMES)
        {
            let slot = self.slots.entry(frame / AUDIO_SLOT_FRAMES).or_default();
            *slot.track(source) = Some(data.into_owned());
            return;
        }

        while frame < end {
            let slot_index = frame / AUDIO_SLOT_FRAMES;
            let frame_in_slot = frame % AUDIO_SLOT_FRAMES;
            let take = (AUDIO_SLOT_FRAMES - frame_in_slot).min(end - frame);
            let source_offset = (frame - start_frame) as usize * channels;
            let destination_offset = frame_in_slot as usize * channels;
            let sample_count = take as usize * channels;
            let slot = self.slots.entry(slot_index).or_default();
            let destination = slot
                .track(source)
                .get_or_insert_with(|| vec![0; SLOT_SAMPLES]);
            destination[destination_offset..destination_offset + sample_count]
                .copy_from_slice(&data[source_offset..source_offset + sample_count]);
            frame += take;
        }
    }

    fn ready_through(&self, now_frame: u64) -> u64 {
        // Each track accepts samples in order. A complete slot can be committed
        // immediately. A missing source can hold it only until the delivery deadline.
        let mut complete = now_frame;
        if self.config.system {
            complete = complete.min(self.system.written_until);
        }
        if self.config.microphone {
            // Only the microphone needs lookahead. Keep the existing delivery
            // deadline even if either endpoint stalls.
            let mut microphone = self.microphone.written_until.min(now_frame);
            if self.microphone.filter.is_some() {
                microphone = microphone.saturating_sub(AUDIO_SLOT_FRAMES);
            }
            complete = complete.min(microphone);
        }
        let max_wait = duration_to_frames_round(
            snow_audio_recorder::MAX_AUDIO_DELIVERY_DELAY,
            AUDIO_SAMPLE_RATE,
        );
        complete.max(now_frame.saturating_sub(max_wait))
    }

    pub(crate) fn emit_ready(
        &mut self,
        active_elapsed: Duration,
        flush: bool,
        encoder: &mut StreamingEncoder,
    ) -> Result<()> {
        self.emit_ready_with(active_elapsed, flush, |id, timestamp, samples| {
            encoder
                .push_audio_track_pcm_i16(id, timestamp, samples)
                .map_err(Into::into)
        })
    }

    pub fn emit_ready_with(
        &mut self,
        active_elapsed: Duration,
        flush: bool,
        mut emit: impl FnMut(&str, u64, &[i16]) -> Result<()>,
    ) -> Result<()> {
        let active_frame = duration_to_frames_round(active_elapsed, AUDIO_SAMPLE_RATE);
        let release_frame = if flush {
            active_frame
        } else {
            self.ready_through(active_frame)
        };
        loop {
            let slot_start = self.next_slot.saturating_mul(AUDIO_SLOT_FRAMES);
            let slot_end = slot_start.saturating_add(AUDIO_SLOT_FRAMES);
            let ready = if flush {
                slot_start < release_frame
            } else {
                slot_end <= release_frame
            };
            if !ready {
                break;
            }
            let slot_index = self.next_slot;
            let mut slot = self.slots.remove(&slot_index).unwrap_or_default();
            let sample_count = (if flush {
                AUDIO_SLOT_FRAMES.min(release_frame.saturating_sub(slot_start))
            } else {
                AUDIO_SLOT_FRAMES
            }) as usize
                * usize::from(AUDIO_CHANNELS);
            if let (Some(filter), Some(pcm)) = (&mut self.microphone.filter, &mut slot.microphone) {
                // A late packet may still fill part of the following slot. At
                // the deadline end this run with silence instead of reading a
                // mutable prefix. At Stop the final partial slot is settled.
                let next_frames = active_frame.saturating_sub(slot_end).min(AUDIO_SLOT_FRAMES);
                let settled = flush
                    || self.microphone.written_until >= slot_end.saturating_add(AUDIO_SLOT_FRAMES);
                let next = self
                    .slots
                    .get(&(slot_index + 1))
                    .and_then(|slot| slot.microphone.as_deref())
                    .filter(|_| settled)
                    .map_or(&[][..], |data| {
                        &data[..next_frames as usize * usize::from(AUDIO_CHANNELS)]
                    });
                filter.process_slot(slot_start, &mut pcm[..sample_count], next);
            }
            let timestamp_ms = slot_index.saturating_mul(AUDIO_SLOT_MS);
            let mut emit_track = |id: &str, samples: Option<Vec<i16>>| {
                let pcm = samples.as_deref().unwrap_or(&SILENT_AUDIO_SLOT);
                emit(id, timestamp_ms, &pcm[..sample_count])
            };
            if self.config.mode == RecordingAudioMode::Mixed {
                emit_track("mixed", slot.into_mixed())?;
            } else {
                for (id, enabled, samples) in [
                    ("system", self.config.system, slot.system),
                    ("microphone", self.config.microphone, slot.microphone),
                ] {
                    if enabled {
                        emit_track(id, samples)?;
                    }
                }
            }
            self.next_slot = self.next_slot.saturating_add(1);
        }
        Ok(())
    }
}
