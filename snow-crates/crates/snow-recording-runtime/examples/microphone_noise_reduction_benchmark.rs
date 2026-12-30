//! One iteration routes 10 ms of captured audio through the production mixer.
//! Run LEVEL[-mono|-irregular|-restart] REPETITIONS. The restart case opens
//! a fresh mixer, switches inputs within a slot and flushes at a partial stop.
#[allow(dead_code)]
#[path = "../../../benchmark-support/memory.rs"]
mod memory;

use snow_audio_recorder::{AudioFormat, AudioPacket, AudioPacketMetadata, AudioSourceKind};
use snow_core::{
    recording_clock::RecordingClock,
    timestamp::{StreamTimestamp, TickFormat},
};
use snow_recording_runtime::{
    MicrophoneNoiseReduction, RecordingAudioConfig, RecordingAudioMode,
    audio_benchmark::{AUDIO_CHANNELS, AUDIO_SAMPLE_RATE, AUDIO_SLOT_FRAMES, LiveAudioMixer},
};
use std::{
    hint::black_box,
    time::{Duration, Instant},
};

const CHANNELS: usize = AUDIO_CHANNELS as usize;
const FRAMES: usize = AUDIO_SLOT_FRAMES as usize;
const SAMPLES: usize = FRAMES * CHANNELS;

fn duration(frame: u64) -> Duration {
    Duration::from_nanos(frame * 1_000_000_000 / u64::from(AUDIO_SAMPLE_RATE))
}

fn main() {
    let (scenario, repetitions) = memory::arguments("low");
    let (level, layout) = scenario.split_once('-').unwrap_or((&scenario, "stereo"));
    let noise_reduction = match level {
        "disabled" => MicrophoneNoiseReduction::Disabled,
        "low" => MicrophoneNoiseReduction::Low,
        "medium" => MicrophoneNoiseReduction::Medium,
        "high" => MicrophoneNoiseReduction::High,
        _ => panic!("expected disabled, low, medium or high"),
    };
    let restart = layout == "restart";
    let irregular = layout == "irregular";
    assert!(matches!(
        layout,
        "stereo" | "mono" | "irregular" | "restart"
    ));
    let audio = RecordingAudioConfig {
        system: irregular || restart,
        microphone: true,
        noise_reduction,
        mode: if restart {
            RecordingAudioMode::Separate
        } else {
            RecordingAudioMode::Mixed
        },
        ..Default::default()
    };
    let mut seed = 123u32;
    let mut input = [0i16; SAMPLES];
    for (i, frame) in input.chunks_exact_mut(CHANNELS).enumerate() {
        let phase = i as f32 * std::f32::consts::TAU / 240.0;
        for sample in frame.iter_mut() {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            *sample = (phase.sin() * 7500.0) as i16 + (seed as i16) / 32;
        }
        if layout == "mono" {
            frame[1] = frame[0];
        }
    }
    let origin = Instant::now();
    let clock = RecordingClock::new(origin);
    let mut mixer = LiveAudioMixer::new(audio.clone());
    let mut position = 0;
    let mut sequence = 0;
    memory::measure(
        &scenario,
        FRAMES as u32,
        AUDIO_CHANNELS.into(),
        repetitions,
        size_of_val(&input) * if audio.system { 2 } else { 1 },
        || {
            if restart {
                mixer = LiveAudioMixer::new(audio.clone());
                position = 0;
                sequence = 0;
            }
            let tick = position / AUDIO_SLOT_FRAMES;
            let split = if irregular || restart {
                if tick.is_multiple_of(2) {
                    FRAMES * 3 / 10
                } else {
                    FRAMES * 6 / 10
                }
            } else {
                FRAMES
            };
            // Vary delivery independently of capture time. A busy worker
            // receives two sub-packets together, up to 7 ms behind capture.
            let lag = if irregular {
                Duration::from_millis([0, 7, 4, 2][(tick % 4) as usize])
            } else {
                Duration::ZERO
            };
            let elapsed = duration(position + AUDIO_SLOT_FRAMES) + lag;
            let now = origin + elapsed;
            for range in [0..split, split..FRAMES] {
                if range.is_empty() {
                    continue;
                }
                sequence += 1;
                for source in [AudioSourceKind::Microphone, AudioSourceKind::System] {
                    if source == AudioSourceKind::System && !audio.system {
                        continue;
                    }
                    let packet = AudioPacket {
                        source,
                        format: AudioFormat::new(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS),
                        frames: range.len() as u32,
                        data: black_box(&input[range.start * CHANNELS..range.end * CHANNELS])
                            .to_vec(),
                        metadata: AudioPacketMetadata {
                            sequence,
                            discontinuity: restart
                                && source == AudioSourceKind::Microphone
                                && range.start > 0,
                            stream_timestamp: Some(StreamTimestamp {
                                instant: origin + duration(position + range.end as u64),
                                raw_os_ticks: None,
                                tick_format: TickFormat::Hns100,
                            }),
                            ..Default::default()
                        },
                    };
                    mixer.insert_packet_at(packet, &clock, now);
                }
            }
            let endpoint = if restart {
                duration(AUDIO_SLOT_FRAMES * 9 / 10)
            } else {
                elapsed
            };
            let mut emitted = 0;
            let mut checksum = 0;
            mixer
                .emit_ready_with(endpoint, restart, |_, _, pcm| {
                    emitted += pcm.len();
                    checksum ^= u64::from(black_box(pcm)[pcm.len() / 2] as u16);
                    Ok(())
                })
                .unwrap();
            if restart {
                assert_eq!(emitted, 2 * SAMPLES * 9 / 10);
            } else if tick > 0 {
                assert_eq!(emitted, SAMPLES);
            }
            position += AUDIO_SLOT_FRAMES;
            checksum
        },
    );
}
