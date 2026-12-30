//! A sample-aligned denoiser for one continuous microphone segment.
use super::{AUDIO_CHANNELS, AUDIO_SAMPLE_RATE, AUDIO_SLOT_FRAMES};
use nnnoiseless::DenoiseState;

const CHANNELS: usize = AUDIO_CHANNELS as usize;
const FRAMES: usize = DenoiseState::FRAME_SIZE;
const _: () =
    assert!(CHANNELS == 2 && AUDIO_SAMPLE_RATE == 48_000 && AUDIO_SLOT_FRAMES as usize == FRAMES);

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum MicrophoneNoiseReduction {
    Disabled,
    #[default]
    Low,
    Medium,
    High,
}

pub(super) struct MicrophoneFilter {
    wet: f32,
    state: Option<Channels>,
}

struct Channels {
    left: Box<DenoiseState<'static>>,
    right: Option<Box<DenoiseState<'static>>>,
}

impl MicrophoneFilter {
    pub fn new(level: MicrophoneNoiseReduction) -> Option<Self> {
        // A fully suppressed sound retains 50%, 20% or none of its amplitude.
        let wet = match level {
            MicrophoneNoiseReduction::Disabled => return None,
            MicrophoneNoiseReduction::Low => 0.5,
            MicrophoneNoiseReduction::Medium => 0.8,
            MicrophoneNoiseReduction::High => 1.0,
        };
        Some(Self { wet, state: None })
    }

    /// The model returns the preceding 10 ms block. Prime once, then use
    /// committed lookahead. Empty lookahead drains the segment with silence.
    pub fn process(&mut self, offset: usize, pcm: &mut [i16], next: &[i16]) {
        let channels = self.state.get_or_insert_with(|| {
            let mut state = Channels {
                left: DenoiseState::new(),
                right: None,
            };
            state.process_block(offset, pcm);
            state
        });
        let (left, right) = channels.process_block(0, next);
        for (index, frame) in pcm.chunks_exact_mut(CHANNELS).enumerate() {
            let i = offset + index;
            let blend = |dry: i16, filtered: f32| {
                (f32::from(dry) * (1.0 - self.wet) + filtered * self.wet).round() as i16
            };
            frame[0] = blend(frame[0], left[i]);
            frame[1] = right
                .as_ref()
                .map_or(frame[0], |output| blend(frame[1], output[i]));
        }
        if next.is_empty() {
            self.state = None;
        }
    }
}

impl Channels {
    fn process_block(
        &mut self,
        offset: usize,
        pcm: &[i16],
    ) -> ([f32; FRAMES], Option<[f32; FRAMES]>) {
        // The converter duplicates mono inputs. Their model histories are
        // identical until the first differing frame, including lookahead.
        // Fork before that block and keep independent histories until reset.
        if self.right.is_none() && pcm.chunks_exact(CHANNELS).any(|f| f[0] != f[1]) {
            self.right = Some(self.left.clone());
        }
        let process = |state: &mut DenoiseState<'_>, channel: usize| {
            let mut input = [0.0; FRAMES];
            let mut output = [0.0; FRAMES];
            for (dst, frame) in input[offset..].iter_mut().zip(pcm.chunks_exact(CHANNELS)) {
                *dst = f32::from(frame[channel]);
            }
            state.process_frame(&mut output, &input);
            output
        };
        let left = process(&mut self.left, 0);
        let right = self.right.as_mut().map(|state| process(state, 1));
        (left, right)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::audio::SLOT_SAMPLES;

    #[test]
    fn duplicated_mono_forks_at_first_difference_and_keeps_both_stereo_histories() {
        let mut seed = 47u32;
        let mut input: Vec<_> = (0..8 * FRAMES)
            .flat_map(|_| {
                seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                [(seed >> 16) as i16 / 4; CHANNELS]
            })
            .collect();
        // The first differing block is initially consumed as lookahead.
        for frame in input[3 * SLOT_SAMPLES..4 * SLOT_SAMPLES].chunks_exact_mut(CHANNELS) {
            frame[1] = -frame[0];
        }
        let mut actual = MicrophoneFilter::new(MicrophoneNoiseReduction::High).unwrap();
        let mut reference = MicrophoneFilter::new(MicrophoneNoiseReduction::High).unwrap();
        // Force independent models from the very first sample.
        reference.state = Some(Channels {
            left: DenoiseState::new(),
            right: Some(DenoiseState::new()),
        });
        let mut primer = input[..SLOT_SAMPLES].to_vec();
        reference.state.as_mut().unwrap().process_block(0, &primer);
        for (i, block) in input.chunks_exact(SLOT_SAMPLES).enumerate() {
            let next = input
                .chunks_exact(SLOT_SAMPLES)
                .nth(i + 1)
                .unwrap_or_default();
            let mut pcm = block.to_vec();
            primer.copy_from_slice(block);
            actual.process(0, &mut pcm, next);
            reference.process(0, &mut primer, next);
            assert_eq!(pcm, primer, "stereo reference at block {i}");
            if next.is_empty() {
                assert!(actual.state.is_none());
            } else {
                assert_eq!(actual.state.as_ref().unwrap().right.is_some(), i >= 2);
            }
        }
        let mut pcm = input[..SLOT_SAMPLES].to_vec();
        actual.process(0, &mut pcm, &input[..SLOT_SAMPLES]);
        assert!(actual.state.as_ref().unwrap().right.is_none());
    }
}
