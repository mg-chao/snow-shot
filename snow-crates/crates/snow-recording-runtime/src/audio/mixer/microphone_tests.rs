use super::tests::test_audio_packet;
use super::*;
use crate::MicrophoneNoiseReduction;
use AudioSourceKind::{Microphone, System};
use MicrophoneNoiseReduction::{Disabled, High, Low, Medium};

const CHANNELS: usize = AUDIO_CHANNELS as usize;
const SLOT: usize = AUDIO_SLOT_FRAMES as usize * CHANNELS;

fn mixer(level: MicrophoneNoiseReduction, system: bool) -> LiveAudioMixer {
    LiveAudioMixer::new(RecordingAudioConfig {
        microphone: true,
        system,
        noise_reduction: level,
        ..Default::default()
    })
}

// Deterministic broadband noise on the left and silence on the right.
fn noise(samples: usize) -> Vec<i16> {
    let mut seed = 123u32;
    (0..samples / CHANNELS)
        .flat_map(|_| {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            [(seed >> 16) as i16 / 16, 0]
        })
        .collect()
}

fn finish(mut mixer: LiveAudioMixer, ms: u64) -> Vec<i16> {
    let mut output = Vec::new();
    mixer
        .emit_ready_with(Duration::from_millis(ms), true, |id, timestamp, pcm| {
            assert_eq!(id, "mixed");
            assert_eq!(timestamp, output.len() as u64 / SLOT as u64 * AUDIO_SLOT_MS);
            output.extend_from_slice(pcm);
            Ok(())
        })
        .unwrap();
    output
}

#[test]
fn bypass_is_exact_and_only_active_filters_hold_one_slot() {
    assert_eq!(MicrophoneNoiseReduction::default(), Low);
    let mut input = noise(SLOT);
    input[..2].copy_from_slice(&[i16::MIN, i16::MAX]);
    let system_only = LiveAudioMixer::new(RecordingAudioConfig {
        system: true,
        ..Default::default()
    });
    for (mut mix, source) in [(system_only, System), (mixer(Disabled, false), Microphone)] {
        mix.insert_samples(source, 0, &input, &(0..u64::MAX));
        assert!(mix.microphone.filter.is_none());
        assert_eq!(mix.ready_through(480), 480);
        assert_eq!(finish(mix, 10), input);
    }

    let mut mix = mixer(Low, true);
    mix.insert_samples(System, 0, &input, &(0..u64::MAX));
    mix.insert_samples(Microphone, 0, &input, &(0..u64::MAX));
    assert_eq!(mix.ready_through(960), 0);
    mix.insert_samples(Microphone, 480, &input, &(0..u64::MAX));
    assert_eq!(mix.ready_through(480), 0);
    assert_eq!(mix.ready_through(960), 480);
    let delay = duration_to_frames_round(
        snow_audio_recorder::MAX_AUDIO_DELIVERY_DELAY,
        AUDIO_SAMPLE_RATE,
    );
    assert_eq!(mix.ready_through(delay + 960), 960);
}

#[test]
fn stronger_levels_reduce_background_and_clicks_without_cross_talk() {
    let mut input = noise(25 * SLOT);
    let click = 20 * SLOT + 124;
    input[click] = 24_000;
    input[click + CHANNELS] = -18_000;
    let mut previous = (u64::MAX, u64::MAX);
    let energy = |samples: &[i16]| {
        samples
            .iter()
            .map(|&x| i64::from(x).pow(2) as u64)
            .sum::<u64>()
    };
    for level in [Disabled, Low, Medium, High] {
        let mut mix = mixer(level, false);
        mix.insert_samples(Microphone, 0, &input, &(0..u64::MAX));
        let pcm = finish(mix, 250);
        assert_eq!(pcm.len(), input.len());
        assert!(pcm.chunks_exact(CHANNELS).all(|frame| frame[1] == 0));
        let background = energy(&pcm[10 * SLOT..19 * SLOT]);
        let transient = energy(&pcm[click..click + 2 * CHANNELS]);
        assert!(
            background < previous.0 && transient < previous.1,
            "{level:?}"
        );
        previous = (background, transient);
    }
}

#[test]
fn streaming_and_mixing_keep_the_exact_filtered_timeline_including_a_partial_stop() {
    let input = noise(7 * SLOT);
    let end = 6 * SLOT + SLOT / 2;
    let system = vec![32_700i16; input.len()];
    let mut mix = mixer(High, true);
    mix.config.mode = RecordingAudioMode::Separate;
    let mut mic_out = Vec::new();
    let mut system_out = Vec::new();
    // Admit the last packet past Stop to check that its tail cannot influence the filter.
    for (ms, start, stop) in [(12, 0, 576), (42, 576, 2016), (65, 2016, 3360)] {
        for (source, pcm) in [(System, &system), (Microphone, &input)] {
            mix.insert_samples(
                source,
                start as u64,
                &pcm[start * CHANNELS..stop * CHANNELS],
                &(0..u64::MAX),
            );
        }
        mix.emit_ready_with(
            Duration::from_millis(ms),
            ms == 65,
            |track, timestamp, pcm| {
                let out = match track {
                    "microphone" => &mut mic_out,
                    "system" => &mut system_out,
                    _ => panic!("unexpected audio track"),
                };
                assert_eq!(timestamp, out.len() as u64 / SLOT as u64 * AUDIO_SLOT_MS);
                out.extend_from_slice(pcm);
                Ok(())
            },
        )
        .unwrap();
    }
    assert_eq!(system_out, system[..end]);
    assert_eq!(mic_out.len(), end);

    // Independently run the mono model, discard its first block and drain with zeros.
    let mut state = nnnoiseless::DenoiseState::new();
    let mut reference = Vec::new();
    for chunk in input[..end].chunks(SLOT).chain([&[][..]]) {
        let mut block = [0.0; SLOT / CHANNELS];
        let mut output = [0.0; SLOT / CHANNELS];
        for (dst, &sample) in block.iter_mut().zip(chunk.iter().step_by(CHANNELS)) {
            *dst = f32::from(sample);
        }
        state.process_frame(&mut output, &block);
        reference.extend(output.map(|sample| sample.round() as i16));
    }
    assert_eq!(
        mic_out
            .iter()
            .step_by(CHANNELS)
            .copied()
            .collect::<Vec<_>>(),
        reference[SLOT / CHANNELS..(SLOT + end) / CHANNELS]
    );
    let mut mixed = mixer(High, true);
    mixed.insert_samples(Microphone, 0, &input[..end], &(0..u64::MAX));
    mixed.insert_samples(System, 0, &system[..end], &(0..u64::MAX));
    let expected: Vec<_> = mic_out
        .iter()
        .zip(system_out)
        .map(|(a, b)| a.saturating_add(b))
        .collect();
    assert_eq!(finish(mixed, 65), expected);
}

#[test]
fn pause_restart_and_drop_isolate_adjacent_runs_inside_a_slot() {
    let origin = Instant::now();
    let at = |ms| origin + Duration::from_millis(ms);
    let input = noise(4 * SLOT);
    let split = SLOT + SLOT / 2;
    let mut first = mixer(Low, false);
    first.insert_samples(Microphone, 0, &input[..split], &(0..u64::MAX));
    let mut second = mixer(Low, false);
    second.insert_samples(Microphone, 720, &input[split..], &(0..u64::MAX));
    let mut expected = finish(first, 15);
    expected.extend_from_slice(&finish(second, 40)[split..]);

    let clock = RecordingClock::new(origin);
    clock.controller().mark_pause(at(15));
    clock.controller().mark_resume(at(25));
    let mut paused = input.clone();
    paused.splice(split..split, [i16::MAX; SLOT]);
    let mut mix = mixer(Low, false);
    mix.insert_packet_at(
        test_audio_packet(Microphone, at(50), 1, paused),
        &clock,
        at(50),
    );
    assert_eq!(finish(mix, 40), expected);

    // The control queue has priority. Both notifications can precede a
    // delayed packet from before the pause, even with no clipped packets.
    let mut mix = mixer(Low, false);
    for event in [
        AudioEvent::Paused { at: at(15) },
        AudioEvent::Resumed {
            at: at(25),
            gap: Duration::from_millis(10),
        },
    ] {
        mix.push_event(event, &clock);
    }
    mix.insert_packet_at(
        test_audio_packet(Microphone, at(15), 1, input[..split].to_vec()),
        &clock,
        at(50),
    );
    mix.insert_packet_at(
        test_audio_packet(Microphone, at(50), 2, input[split..].to_vec()),
        &clock,
        at(50),
    );
    assert_eq!(finish(mix, 40), expected);

    // A device can restart its sequence or flag a discontinuity even
    // when the two accepted packets touch on the recording timeline.
    let clock = RecordingClock::new(origin);
    for (sequence, discontinuity) in [(1, false), (4, false), (3, true)] {
        let mut mix = mixer(Low, false);
        mix.insert_packet_at(
            test_audio_packet(Microphone, at(15), 2, input[..split].to_vec()),
            &clock,
            at(40),
        );
        let mut next = test_audio_packet(Microphone, at(40), sequence, input[split..].to_vec());
        next.metadata.discontinuity = discontinuity;
        mix.insert_packet_at(next, &clock, at(40));
        assert_eq!(finish(mix, 40), expected);
    }

    for event in [
        AudioEvent::SourceRestarted {
            source: Microphone,
            old_device_id: None,
            new_device_id: "replacement".into(),
            downtime: Duration::ZERO,
        },
        AudioEvent::PacketDropped {
            source: Microphone,
            dropped_frames: 480,
        },
    ] {
        let mut mix = mixer(Low, false);
        let sequence = if matches!(event, AudioEvent::PacketDropped { .. }) {
            4
        } else {
            1
        };
        mix.insert_packet_at(
            test_audio_packet(Microphone, at(15), 2, input[..split].to_vec()),
            &clock,
            at(40),
        );
        mix.push_event(event, &clock);
        mix.insert_packet_at(
            test_audio_packet(Microphone, at(40), sequence, input[split..].to_vec()),
            &clock,
            at(40),
        );
        assert_eq!(finish(mix, 40), expected);
    }
}

#[test]
fn gaps_are_silent_and_never_carry_microphone_history_forward() {
    let input = noise(2 * SLOT);
    let mut separate = mixer(High, false);
    separate.insert_samples(Microphone, 0, &input, &(0..u64::MAX));
    let segment = finish(separate, 20);
    let mut mix = mixer(High, false);
    mix.insert_samples(Microphone, 0, &input, &(0..u64::MAX));
    mix.insert_samples(Microphone, 1440, &input, &(0..u64::MAX));
    let pcm = finish(mix, 50);
    assert_eq!(pcm[..2 * SLOT], segment);
    assert_eq!(pcm[2 * SLOT..3 * SLOT], [0; SLOT]);
    assert_eq!(pcm[3 * SLOT..], segment);
}

#[test]
fn delivery_deadline_never_primes_the_filter_with_an_incomplete_next_slot() {
    let input = noise(2 * SLOT);
    let split = SLOT + SLOT / 2;
    let mut mix = mixer(Low, false);
    mix.insert_samples(Microphone, 0, &input[..split], &(0..u64::MAX));
    let mut emitted = Vec::new();
    mix.emit_ready_with(
        snow_audio_recorder::MAX_AUDIO_DELIVERY_DELAY + Duration::from_millis(AUDIO_SLOT_MS),
        false,
        |_, _, pcm| {
            emitted.extend_from_slice(pcm);
            Ok(())
        },
    )
    .unwrap();
    let mut prefix = mixer(Low, false);
    prefix.insert_samples(Microphone, 0, &input[..SLOT], &(0..u64::MAX));
    assert_eq!(emitted, finish(prefix, 10));

    // A delayed packet completes the partially queued slot after the first was released.
    mix.insert_samples(Microphone, 720, &input[split..], &(0..u64::MAX));
    let mut suffix = mixer(Low, false);
    suffix.insert_samples(Microphone, 0, &input[SLOT..], &(0..u64::MAX));
    assert_eq!(mix.dropped_frames, 0);
    let expected = finish(suffix, 10);
    mix.emit_ready_with(Duration::from_millis(20), true, |_, timestamp, pcm| {
        assert_eq!(timestamp, 10);
        emitted.extend_from_slice(pcm);
        Ok(())
    })
    .unwrap();
    assert_eq!(emitted[SLOT..], expected);
}

fn drain_microphone_events(
    queue: &snow_core::stream_queue::StreamQueue<AudioEvent>,
    clock: &RecordingClock,
    mix: &mut LiveAudioMixer,
) {
    while let Ok((event, _)) = queue.try_recv() {
        mix.push_event(event, clock);
    }
}

#[test]
fn microphone_continuity_restart_preserves_queued_old_device_pcm() {
    let origin = Instant::now() - Duration::from_secs(1);
    let clock = RecordingClock::new(origin);
    let at = |ms| origin + Duration::from_millis(ms);
    let input = noise(6 * SLOT);
    let render = |drain_before_restart: bool| {
        let queue = snow_core::stream_queue::StreamQueue::new(8);
        let mut mix = mixer(Low, false);
        let packet = |end, seq, data| test_audio_packet(Microphone, at(end), seq, data);
        queue.push(AudioEvent::Packet(packet(
            20,
            1,
            input[..2 * SLOT].to_vec(),
        )));
        drain_microphone_events(&queue, &clock, &mut mix);
        queue.push(AudioEvent::Packet(packet(
            40,
            2,
            input[2 * SLOT..4 * SLOT].to_vec(),
        )));
        if drain_before_restart {
            drain_microphone_events(&queue, &clock, &mut mix);
        }
        // A control event has priority over the second old-device packet.
        queue.push(AudioEvent::SourceRestarted {
            source: Microphone,
            old_device_id: None,
            new_device_id: "replacement".into(),
            downtime: Duration::from_millis(30),
        });
        let mut replacement = packet(90, 3, input[4 * SLOT..].to_vec());
        replacement.metadata.discontinuity = true;
        queue.push(AudioEvent::Packet(replacement));
        drain_microphone_events(&queue, &clock, &mut mix);
        finish(mix, 90)
    };
    let normal = render(true);
    let delayed = render(false);
    let changed = normal[..4 * SLOT]
        .iter()
        .zip(&delayed)
        .filter(|(a, b)| a != b)
        .count();
    assert_eq!(
        changed, 0,
        "a restart changed PCM captured by the old device"
    );
}

#[test]
fn microphone_continuity_delayed_pre_pause_packet_preserves_resume_gap() {
    let origin = Instant::now() - Duration::from_secs(1);
    let at = |ms| origin + Duration::from_millis(ms);
    let clock = RecordingClock::new(origin);
    clock.controller().mark_pause(at(10));
    clock.controller().mark_resume(at(30));
    // Wall-clock 0..10 and 40..50 become active 0..10 and 20..30.
    // Keep the 10 ms of silence after Resume, regardless of queue timing.
    for level in [Disabled, Low] {
        let queue = snow_core::stream_queue::StreamQueue::new(8);
        let mut mix = mixer(level, false);
        queue.push(AudioEvent::Packet(test_audio_packet(
            Microphone,
            at(10),
            1,
            vec![1000; SLOT],
        )));
        queue.push(AudioEvent::Paused { at: at(10) });
        queue.push(AudioEvent::Resumed {
            at: at(30),
            gap: Duration::from_millis(20),
        });
        queue.push(AudioEvent::Packet(test_audio_packet(
            Microphone,
            at(50),
            2,
            vec![6000; SLOT],
        )));
        drain_microphone_events(&queue, &clock, &mut mix);
        let output = finish(mix, 30);
        let nonzero = output[SLOT..2 * SLOT].iter().filter(|&&x| x != 0).count();
        assert_eq!(nonzero, 0, "{level:?} moved resumed audio into a gap");
        assert!(output[2 * SLOT..].iter().any(|&x| x != 0));
    }
}

#[test]
fn microphone_continuity_clock_reanchor_isolates_surviving_packets() {
    // Mirror live_audio_mixer_reanchoring_preserves_queued_pcm_and_counts_overlap.
    // Packets 12..=21 overlap the queued audio and are discarded by the mixer.
    let origin = Instant::now();
    let clock = RecordingClock::new(origin);
    let input = noise(22 * SLOT);
    let mut mix = mixer(Low, false);
    for (index, chunk) in input.chunks_exact(SLOT).enumerate() {
        let sequence = index as u64 + 1;
        let estimated = sequence <= 11;
        let end_ms = if estimated { 110 } else { sequence * 10 };
        let at = origin + Duration::from_millis(end_ms);
        let mut packet = test_audio_packet(Microphone, at, sequence, chunk.to_vec());
        packet.metadata.capture_time_estimated = estimated;
        mix.insert_packet_at(packet, &clock, at);
    }
    assert_eq!(mix.dropped_frames, 4_800);
    let output = finish(mix, 220);

    // Packet 11 must drain without packet 22 as lookahead. Packet 22 starts fresh.
    let mut before = mixer(Low, false);
    before.insert_samples(Microphone, 4_800, &input[..11 * SLOT], &(0..u64::MAX));
    let mut after = mixer(Low, false);
    after.insert_samples(Microphone, 0, &input[21 * SLOT..], &(0..u64::MAX));
    let mut expected = finish(before, 210);
    expected.extend(finish(after, 10));
    let changed = |slot: usize| {
        let range = slot * SLOT..(slot + 1) * SLOT;
        output[range.clone()]
            .iter()
            .zip(&expected[range])
            .filter(|(a, b)| a != b)
            .count()
    };
    assert_eq!(
        (changed(20), changed(21)),
        (0, 0),
        "filter crossed discarded PCM"
    );
}

// Two synthetic voiced syllables with a rising pitch, vowel formants and
// different volumes. Keep a clean reference so that muting the microphone
// or shifting its output a block cannot pass an attenuation-only test.
fn voiced_syllables() -> Vec<i16> {
    let mut clean = vec![0; 80 * SLOT];
    for (start, volume) in [(20, 1.0), (52, 0.30)] {
        let mut phase = 0.0;
        for (i, frame) in clean[start * SLOT..(start + 22) * SLOT]
            .chunks_exact_mut(CHANNELS)
            .enumerate()
        {
            let t = i as f64 / f64::from(AUDIO_SAMPLE_RATE);
            phase += std::f64::consts::TAU * (120.0 + 130.0 * t) / f64::from(AUDIO_SAMPLE_RATE);
            let envelope = (t / 0.008).min(1.0).min((0.22 - t) / 0.03);
            let vowel = [
                (1, 0.8),
                (2, 0.3),
                (4, 0.55),
                (5, 1.0),
                (6, 0.6),
                (9, 0.3),
                (10, 0.25),
                (18, 0.15),
            ]
            .into_iter()
            .map(|(harmonic, weight)| weight * (phase * f64::from(harmonic)).sin())
            .sum::<f64>();
            frame.fill((volume * 4600.0 * envelope * vowel).round() as i16);
        }
    }
    clean
}

#[test]
fn reduction_preserves_voiced_onsets_and_quiet_syllables_in_noise() {
    let clean = voiced_syllables();
    let mut input = clean.clone();
    for (frame, noise) in input
        .chunks_exact_mut(CHANNELS)
        .zip(noise(clean.len()).chunks_exact(CHANNELS))
    {
        frame.fill(frame[0] + noise[0] / 4);
    }
    let dot = |a: &[i16], b: &[i16]| {
        a.iter()
            .zip(b)
            .map(|(&a, &b)| f64::from(a) * f64::from(b))
            .sum::<f64>()
    };
    for level in [Low, Medium, High] {
        let mut mix = mixer(level, false);
        mix.insert_samples(Microphone, 0, &input, &(0..u64::MAX));
        let pcm = finish(mix, 800);
        assert_eq!(pcm.len(), input.len());
        assert!(pcm.iter().all(|s| s.unsigned_abs() < i16::MAX as u16));
        let background = 8 * SLOT..19 * SLOT;
        let rms_ratio = (dot(&pcm[background.clone()], &pcm[background.clone()])
            / dot(&input[background.clone()], &input[background]))
        .sqrt();
        assert!(rms_ratio < 0.95, "{level:?} background: {rms_ratio}");
        for (start, end) in [(20, 24), (24, 41), (52, 56), (56, 73)] {
            let range = start * SLOT..end * SLOT;
            let voice = &clean[range.clone()];
            let at = |shift: isize| {
                let i = range.start.checked_add_signed(shift).unwrap();
                dot(voice, &pcm[i..i + voice.len()]) / dot(voice, voice)
            };
            let gain = at(0);
            assert!((0.80..1.15).contains(&gain), "{level:?} {start}: {gain}");
            assert!(gain > at(-(SLOT as isize)) && gain > at(SLOT as isize));
        }
    }
}
