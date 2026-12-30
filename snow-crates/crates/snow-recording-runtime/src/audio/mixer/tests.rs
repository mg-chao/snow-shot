use super::*;
use crate::MicrophoneNoiseReduction;

fn unfiltered_mixer(system: bool, microphone: bool) -> LiveAudioMixer {
    LiveAudioMixer::new(RecordingAudioConfig {
        system,
        microphone,
        noise_reduction: MicrophoneNoiseReduction::Disabled,
        ..Default::default()
    })
}

fn mix_audio_slot(slot: AudioMixSlot, sample_count: usize) -> Vec<i16> {
    slot.into_mixed().as_deref().unwrap_or(&SILENT_AUDIO_SLOT)[..sample_count].to_vec()
}

#[test]
fn mix_audio_slot_reuses_pcm_and_handles_partial_slots() {
    for (system, microphone, expected) in [
        (None, None, [0, 0]),
        (Some(vec![20, -30, 77]), None, [20, -30]),
        (None, Some(vec![40, 30, 88]), [40, 30]),
        (
            Some(vec![i16::MAX, i16::MIN, 0]),
            Some(vec![1, -1, 10]),
            [i16::MAX, i16::MIN],
        ),
    ] {
        let slot = AudioMixSlot { system, microphone };
        let buffer = slot
            .system
            .as_deref()
            .or(slot.microphone.as_deref())
            .unwrap_or(&SILENT_AUDIO_SLOT)
            .as_ptr();
        let mixed = slot.into_mixed();
        let mixed = &mixed.as_deref().unwrap_or(&SILENT_AUDIO_SLOT)[..2];
        assert_eq!(mixed, expected);
        assert_eq!(mixed.as_ptr(), buffer);
    }
}

#[test]
fn live_audio_mixer_preserves_backlog_after_recording_worker_stalls() {
    // Overlay composition/encoding can delay the consumer while capture continues.
    // All packets here fit in the capture queue, and none has been emitted yet.
    let started_at = Instant::now() - Duration::from_secs(1);
    let clock = RecordingClock::new(started_at);
    for sources in [
        vec![AudioSourceKind::System],
        vec![AudioSourceKind::Microphone],
        vec![AudioSourceKind::System, AudioSourceKind::Microphone],
    ] {
        let mut mixer = unfiltered_mixer(true, true);
        for source in &sources {
            for index in 0..20 {
                mixer.insert_packet(
                    test_audio_packet(
                        *source,
                        started_at + Duration::from_millis((index + 1) * 10),
                        index + 1,
                        vec![index as i16 + 1; 960],
                    ),
                    &clock,
                );
            }
        }
        assert_eq!(mixer.dropped_frames, 0, "queued PCM must not be discarded");
        for index in 0..20 {
            let actual = mix_audio_slot(mixer.slots.remove(&index).unwrap_or_default(), 960);
            assert_eq!(actual, vec![(index as i16 + 1) * sources.len() as i16; 960]);
        }
    }
}

#[test]
fn live_audio_pause_observations_do_not_shift_resumed_pcm() {
    let start = Instant::now() - Duration::from_secs(1);
    let clock = RecordingClock::new(start);
    clock
        .controller()
        .mark_pause(start + Duration::from_millis(100));
    clock
        .controller()
        .mark_resume(start + Duration::from_millis(300));
    let mut mixer = unfiltered_mixer(true, false);
    for (at, value) in [(100, 1), (200, 2), (320, 3)] {
        mixer.insert_packet(
            test_audio_packet(
                AudioSourceKind::System,
                start + Duration::from_millis(at),
                at,
                vec![value; 960],
            ),
            &clock,
        );
    }
    assert_eq!(
        mix_audio_slot(mixer.slots.remove(&9).unwrap(), 960),
        vec![1; 960]
    );
    assert_eq!(
        mix_audio_slot(mixer.slots.remove(&11).unwrap(), 960),
        vec![3; 960]
    );
    assert!(
        mixer.slots.is_empty(),
        "paused PCM must not enter the active timeline"
    );
}

#[test]
fn live_audio_separate_sources_keep_silence_and_a_common_endpoint() {
    // Exercise the same routing sink used by the encoder with exact PCM assertions.
    for mixed in [false, true] {
        let mut mixer = unfiltered_mixer(true, true);
        if !mixed {
            mixer.config.mode = RecordingAudioMode::Separate;
        }
        let writable = mixer.writable_audio_frames(Duration::from_millis(1010));
        mixer.insert_samples(
            AudioSourceKind::System,
            0,
            &vec![1000; 48_480 * 2],
            &writable,
        );
        mixer.insert_samples(
            AudioSourceKind::Microphone,
            24_000,
            &vec![2000; 24_480 * 2],
            &writable,
        );
        let mut tracks: BTreeMap<String, Vec<i16>> = BTreeMap::new();
        let mut timestamps: BTreeMap<String, Vec<u64>> = BTreeMap::new();
        mixer
            .emit_ready_with(
                Duration::from_millis(1001),
                true,
                |id, timestamp, samples| {
                    tracks
                        .entry(id.into())
                        .or_default()
                        .extend_from_slice(samples);
                    timestamps.entry(id.into()).or_default().push(timestamp);
                    Ok(())
                },
            )
            .unwrap();
        assert_eq!(mixer.dropped_frames, 0);
        for samples in tracks.values() {
            assert_eq!(samples.len(), 48_048 * 2);
        }
        if mixed {
            assert_eq!(tracks.len(), 1);
            assert!(
                tracks["mixed"][..48_000]
                    .iter()
                    .all(|sample| *sample == 1000)
            );
            assert!(
                tracks["mixed"][48_000..]
                    .iter()
                    .all(|sample| *sample == 3000)
            );
        } else {
            assert_eq!(tracks.len(), 2);
            assert!(tracks["system"].iter().all(|sample| *sample == 1000));
            assert!(
                tracks["microphone"][..48_000]
                    .iter()
                    .all(|sample| *sample == 0)
            );
            assert!(
                tracks["microphone"][48_000..]
                    .iter()
                    .all(|sample| *sample == 2000)
            );
            assert_eq!(timestamps["system"], timestamps["microphone"]);
            assert_eq!(timestamps["system"].last(), Some(&1000));
        }
    }
}

#[test]
fn live_audio_final_flush_stops_inside_the_last_pcm_slot() {
    let dir = tempfile::tempdir().unwrap();
    let mut config = snow_recording_export::StreamingEncoderConfig::mp4(
        dir.path().join("endpoint.mp4"),
        4,
        4,
        30,
    );
    config.audio = RecordingAudioConfig {
        system: true,
        ..Default::default()
    }
    .tracks(snow_recording_export::ExportFormat::Mp4);
    let mut encoder = StreamingEncoder::create(config).unwrap();
    encoder
        .push_raster_rgba_frame_at_pts(0, vec![128; 4 * 4 * 4].into())
        .unwrap();
    let mut mixer = unfiltered_mixer(true, false);
    mixer.insert_samples(
        AudioSourceKind::System,
        0,
        &vec![1000; 48_480 * 2],
        &mixer.writable_audio_frames(Duration::from_millis(1010)),
    );
    mixer
        .emit_ready(Duration::from_millis(1001), true, &mut encoder)
        .unwrap();
    let report = encoder.finish_at_pts(31).unwrap();
    assert_eq!(
        report.encoded_audio_frames, 48_048,
        "finalization must not emit the rest of the 10ms slot"
    );
    assert_eq!(report.dropped_audio_frames, 0);
}

#[test]
fn live_audio_mixer_accepts_delayed_start_but_never_rewrites_emitted_audio() {
    let mut mixer = unfiltered_mixer(true, false);
    let samples = vec![1000; 960];
    let elapsed = Duration::from_millis(500);
    // A source can initialize after the worker starts, including at final drain.
    mixer.insert_samples(
        AudioSourceKind::System,
        23_520,
        &samples,
        &mixer.writable_audio_frames(elapsed),
    );
    assert_eq!(mixer.dropped_frames, 0);
    assert_eq!(
        mix_audio_slot(mixer.slots.remove(&49).unwrap(), 960),
        samples
    );

    mixer.next_slot = 50;
    let writable = mixer.writable_audio_frames(elapsed);
    mixer.insert_samples(AudioSourceKind::System, 23_520, &samples, &writable);
    assert!(mixer.slots.is_empty());
    assert_eq!(mixer.dropped_frames, 480);

    // A stalled consumer must not allow genuinely future timestamps either.
    mixer.insert_samples(AudioSourceKind::System, 48_000, &samples, &writable);
    assert!(mixer.slots.is_empty());
    assert_eq!(mixer.dropped_frames, 960);
}

#[test]
fn live_audio_mixer_trims_only_the_overlapping_prefix() {
    let mut mixer = unfiltered_mixer(true, false);
    let writable = mixer.writable_audio_frames(Duration::ZERO);
    mixer.insert_samples(AudioSourceKind::System, 0, &[1; 960], &writable);
    let samples: Vec<i16> = (2..=961).collect();
    mixer.insert_samples(AudioSourceKind::System, 240, &samples, &writable);

    assert_eq!(mixer.dropped_frames, 240);
    assert_eq!(mixer.slots[&0].system.as_deref(), Some([1; 960].as_slice()));
    let tail = mixer.slots[&1].system.as_deref().unwrap();
    assert_eq!(&tail[..480], &samples[480..]);
    assert_eq!(&tail[480..], &[0; 480]);
}

#[test]
fn live_audio_mixer_preserves_late_microphone_blocks_alongside_system_audio() {
    // A 48 kHz input tap delivers 100 ms of PCM plus device and scheduling latency.
    // The mixer wakes every 10 ms and may already have system audio for those slots.
    const BLOCKS: u64 = 8;
    let origin = Instant::now();
    let clock = RecordingClock::new(origin);
    let microphone: Vec<i16> = (0..BLOCKS * 4800)
        .flat_map(|i| {
            let level = (i % 997) as i16 - 498;
            [level, -level]
        })
        .collect();
    let system = [11i16, 22].repeat(480);
    for mixed in [false, true] {
        let mut mixer = unfiltered_mixer(true, true);
        if !mixed {
            mixer.config.mode = RecordingAudioMode::Separate;
        }
        let mut tracks = BTreeMap::<String, Vec<i16>>::new();
        let mut emit = |id: &str, ms: u64, pcm: &[i16]| {
            let track = tracks.entry(id.to_owned()).or_default();
            assert_eq!(track.len() as u64, ms * 48 * 2);
            track.extend_from_slice(pcm);
            Ok(())
        };
        for tick in 1..=BLOCKS * 10 + 2 {
            let elapsed = Duration::from_millis(tick * 10);
            let now = origin + elapsed;
            if tick <= BLOCKS * 10 {
                mixer.insert_packet_at(
                    test_audio_packet(AudioSourceKind::System, now, tick, system.clone()),
                    &clock,
                    now,
                );
            }
            if tick >= 12 && tick % 10 == 2 {
                let end = (tick / 10) as usize * 9600;
                let packet = test_audio_packet(
                    AudioSourceKind::Microphone,
                    now - Duration::from_millis(20),
                    tick / 10,
                    microphone[end - 9600..end].to_vec(),
                );
                mixer.insert_packet_at(packet, &clock, now);
            }
            mixer.emit_ready_with(elapsed, false, &mut emit).unwrap();
        }
        mixer
            .emit_ready_with(Duration::from_millis(BLOCKS * 100), true, emit)
            .unwrap();
        assert_eq!(mixer.dropped_frames, 0);
        let system_track = system.repeat(BLOCKS as usize * 10);
        if mixed {
            let expected = microphone
                .iter()
                .zip(system_track)
                .map(|(mic, sys)| mic + sys);
            assert!(tracks["mixed"].iter().copied().eq(expected));
        } else {
            assert!(tracks["microphone"] == microphone);
            assert!(tracks["system"] == system_track);
        }
    }
}

#[test]
fn live_audio_mixer_keeps_batched_ten_ms_packets_from_either_endpoint() {
    // A delayed WASAPI wake can deliver many individually timestamped packets at once.
    let origin = Instant::now();
    let clock = RecordingClock::new(origin);
    for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
        let mut mixer = unfiltered_mixer(
            source == AudioSourceKind::System,
            source == AudioSourceKind::Microphone,
        );
        let mut output = Vec::new();
        for tick in 1..=48 {
            let elapsed = Duration::from_millis(tick * 10);
            if tick % 16 == 0 {
                for seq in tick - 15..=tick {
                    let end = origin + Duration::from_millis(seq * 10);
                    let data = [seq as i16, -(seq as i16)].repeat(480);
                    mixer.insert_packet_at(
                        test_audio_packet(source, end, seq, data),
                        &clock,
                        origin + elapsed,
                    );
                }
            }
            mixer
                .emit_ready_with(elapsed, false, |_, _, pcm| {
                    output.extend_from_slice(pcm);
                    Ok(())
                })
                .unwrap();
        }
        assert_eq!(mixer.dropped_frames, 0, "{source:?}");
        assert_eq!(output.len(), 48 * 960);
        for (index, frame) in output.chunks_exact(2).enumerate() {
            let seq = (index / 480 + 1) as i16;
            assert_eq!(frame, [seq, -seq], "{source:?} frame {index}");
        }
    }
}

#[test]
fn live_audio_mixer_releases_system_audio_when_the_microphone_stalls() {
    let origin = Instant::now();
    let clock = RecordingClock::new(origin);
    let mut mixer = unfiltered_mixer(true, true);
    let mut output = Vec::new();
    for tick in 1..=60 {
        let elapsed = Duration::from_millis(tick * 10);
        let now = origin + elapsed;
        mixer.insert_packet_at(
            test_audio_packet(AudioSourceKind::System, now, tick, vec![100; 960]),
            &clock,
            now,
        );
        if tick == 1 {
            mixer.insert_packet_at(
                test_audio_packet(AudioSourceKind::Microphone, now, tick, vec![200; 960]),
                &clock,
                now,
            );
        }
        mixer
            .emit_ready_with(elapsed, false, |_, _, pcm| {
                output.extend_from_slice(pcm);
                Ok(())
            })
            .unwrap();
        if tick == 1 {
            assert_eq!(output, [300; 960]);
        }
    }
    assert_eq!(output.len(), 10 * 960);
    assert!(output[960..].iter().all(|&sample| sample == 100));
}

#[test]
fn live_audio_mixer_preserves_contiguous_samples_despite_timestamp_jitter() {
    for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
        let started_at = Instant::now();
        let clock = RecordingClock::new(started_at);
        let mut mixer = unfiltered_mixer(true, true);
        let mut expected = Vec::new();
        for (index, end_us) in [10_000, 20_500, 29_500].into_iter().enumerate() {
            let data: Vec<i16> = (0..960)
                .map(|sample| (index * 960 + sample + 1) as i16)
                .collect();
            expected.extend_from_slice(&data);
            mixer.insert_packet(
                test_audio_packet(
                    source,
                    started_at + Duration::from_micros(end_us),
                    index as u64 + 1,
                    data,
                ),
                &clock,
            );
        }
        let actual: Vec<i16> = (0..3)
            .flat_map(|slot| mix_audio_slot(mixer.slots.remove(&slot).unwrap_or_default(), 960))
            .collect();
        let mismatches = actual.iter().zip(&expected).filter(|(a, b)| a != b).count();
        assert_eq!(
            mismatches, 0,
            "{source:?}: contiguous PCM must survive timestamp jitter"
        );
    }
}

#[test]
fn live_audio_mixer_preserves_pcm_across_clock_corrections() {
    const PACKETS: u64 = 2_000;
    for drift_per_packet_ns in [-10_000i64, 10_000] {
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let mut mixer = unfiltered_mixer(true, false);
        mixer.config.mode = RecordingAudioMode::Separate;
        let mut checked_slots = 0;
        let mut silent_slots = 0;
        for seq in 1..=PACKETS {
            let elapsed = Duration::from_nanos(
                10_000_000 + (seq - 1) * (10_000_000i64 + drift_per_packet_ns) as u64,
            );
            let now = origin + elapsed;
            let samples = [1200, -800].repeat(480);
            mixer.insert_packet_at(
                test_audio_packet(AudioSourceKind::System, now, seq, samples),
                &clock,
                now,
            );
            mixer
                .emit_ready_with(elapsed, false, |id, ms, pcm| {
                    assert_eq!(id, "system");
                    if ms >= 100 {
                        checked_slots += 1;
                        // A constant stereo fixture makes gaps and channel mixing visible.
                        if pcm.chunks_exact(2).any(|pair| pair != [1200, -800]) {
                            silent_slots += 1;
                        }
                    }
                    Ok(())
                })
                .unwrap();
        }
        assert!(checked_slots > 1_970);
        assert_eq!(
            silent_slots, 0,
            "continuous PCM was lost with clock drift of {drift_per_packet_ns} ns/packet"
        );
        assert_eq!(mixer.dropped_frames, 0);
    }
}

#[test]
fn live_audio_mixer_preserves_pcm_when_estimated_packets_are_read_together() {
    for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
        let origin = Instant::now();
        let clock = RecordingClock::new(origin);
        let mut mixer = unfiltered_mixer(true, true);
        mixer.config.mode = RecordingAudioMode::Separate;
        let samples: Vec<i16> = (1..=960).collect();
        for seq in 1..=18 {
            let batched = (11..=18).contains(&seq);
            let elapsed = Duration::from_millis(if batched { 180 } else { seq * 10 });
            let now = origin + elapsed;
            let mut packet = test_audio_packet(source, now, seq, samples.clone());
            packet.metadata.capture_time_estimated = batched;
            mixer.insert_packet_at(packet, &clock, now);
        }
        let mut emitted = 0;
        mixer
            .emit_ready_with(Duration::from_millis(180), true, |id, _, pcm| {
                if (id == "system") == (source == AudioSourceKind::System) {
                    assert_eq!(pcm, samples);
                    emitted += 1;
                }
                Ok(())
            })
            .unwrap();
        assert_eq!(emitted, 18);
        assert_eq!(mixer.dropped_frames, 0);
    }
}

#[test]
fn live_audio_mixer_reanchoring_preserves_queued_pcm_and_counts_overlap() {
    let origin = Instant::now();
    let clock = RecordingClock::new(origin);
    let mut mixer = unfiltered_mixer(true, false);
    mixer.config.mode = RecordingAudioMode::Separate;
    for sequence in 1..=22 {
        let estimated = sequence <= 11;
        let end_ms = if estimated { 110 } else { sequence * 10 };
        let now = origin + Duration::from_millis(end_ms);
        let mut packet = test_audio_packet(
            AudioSourceKind::System,
            now,
            sequence,
            vec![sequence as i16; 960],
        );
        packet.metadata.capture_time_estimated = estimated;
        mixer.insert_packet_at(packet, &clock, now);
    }
    mixer
        .emit_ready_with(Duration::from_millis(220), true, |id, ms, pcm| {
            assert_eq!(id, "system");
            let expected = match ms {
                100..=200 => (ms / 10 - 9) as i16,
                210 => 22,
                _ => 0,
            };
            assert!(pcm.iter().all(|&sample| sample == expected), "slot {ms} ms");
            Ok(())
        })
        .unwrap();
    assert_eq!(mixer.dropped_frames, 10 * 480);
}

pub(super) fn test_audio_packet(
    source: AudioSourceKind,
    end: Instant,
    sequence: u64,
    data: Vec<i16>,
) -> AudioPacket {
    AudioPacket {
        source,
        format: AUDIO_FORMAT,
        frames: (data.len() / usize::from(AUDIO_CHANNELS)) as u32,
        data,
        metadata: snow_audio_recorder::AudioPacketMetadata {
            sequence,
            stream_timestamp: Some(snow_core::timestamp::StreamTimestamp {
                instant: end,
                raw_os_ticks: None,
                tick_format: snow_core::timestamp::TickFormat::Hns100,
            }),
            ..Default::default()
        },
    }
}

#[test]
fn live_audio_packets_clip_startup_pause_and_accepted_stop_samples() {
    let origin = Instant::now();
    let clock = RecordingClock::new(origin);
    clock.controller().mark_pause(origin);
    clock
        .controller()
        .mark_resume(origin + Duration::from_millis(10));
    clock
        .controller()
        .mark_pause(origin + Duration::from_millis(20));
    clock
        .controller()
        .mark_resume(origin + Duration::from_millis(30));
    clock
        .controller()
        .mark_pause(origin + Duration::from_millis(40));
    for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
        let mut mixer = unfiltered_mixer(true, true);
        // One packet contains pre-roll, active audio, a pause, resumed audio
        // and samples captured after the accepted Stop boundary.
        let mut pcm = Vec::new();
        for value in [9000, 1000, 9000, 2000, 9000] {
            pcm.extend(vec![value; 480 * usize::from(AUDIO_CHANNELS)]);
        }
        mixer.insert_packet(
            test_audio_packet(source, origin + Duration::from_millis(50), 1, pcm),
            &clock,
        );
        let actual: Vec<_> = (0..2)
            .flat_map(|slot| mix_audio_slot(mixer.slots.remove(&slot).unwrap(), 960))
            .collect();
        assert_eq!(&actual[..960], &[1000; 960]);
        assert_eq!(&actual[960..], &[2000; 960]);
        assert!(mixer.slots.is_empty());
    }
}

#[test]
fn live_audio_mixer_keeps_delayed_pre_pause_pcm() {
    let origin = Instant::now() - Duration::from_secs(1);
    let clock = RecordingClock::new(origin);
    clock
        .controller()
        .mark_pause(origin + Duration::from_millis(10));
    let mut mixer = unfiltered_mixer(false, true);
    let mut pcm = vec![123; 960];
    pcm.extend([456; 960]);
    mixer.push_event(
        AudioEvent::Packet(test_audio_packet(
            AudioSourceKind::Microphone,
            origin + Duration::from_millis(20),
            1,
            pcm,
        )),
        &clock,
    );

    let mut output = Vec::new();
    mixer
        .emit_ready_with(
            clock.active_elapsed_duration(Instant::now()),
            true,
            |_, _, pcm| {
                output.extend_from_slice(pcm);
                Ok(())
            },
        )
        .unwrap();
    assert_eq!(output, [123; 960]);
}

#[test]
fn live_audio_mixer_realigns_at_stream_boundaries() {
    let started_at = Instant::now();
    for (sequence, discontinuity, pause_ms) in [(3, false, 0), (1, true, 0), (2, false, 10)] {
        let clock = RecordingClock::new(started_at);
        if pause_ms > 0 {
            clock
                .controller()
                .mark_pause(started_at + Duration::from_millis(10));
            clock
                .controller()
                .mark_resume(started_at + Duration::from_millis(10 + pause_ms));
        }
        let mut mixer = unfiltered_mixer(true, true);
        mixer.insert_packet(
            test_audio_packet(
                AudioSourceKind::System,
                started_at + Duration::from_millis(10),
                1,
                vec![1000; 960],
            ),
            &clock,
        );
        let now = started_at + Duration::from_millis(30 + pause_ms);
        let mut packet = test_audio_packet(AudioSourceKind::System, now, sequence, vec![2000; 960]);
        packet.metadata.discontinuity = discontinuity;
        mixer.insert_packet_at(packet, &clock, now);
        assert!(
            !mixer.slots.contains_key(&1),
            "a real gap must remain silent"
        );
        assert_eq!(
            mix_audio_slot(mixer.slots.remove(&2).unwrap(), 960),
            vec![2000; 960]
        );
    }
}

#[test]
fn live_audio_mixer_keeps_source_positions_independent_and_realigns_discontinuities() {
    let started_at = Instant::now();
    let clock = RecordingClock::new(started_at);
    let mut mixer = unfiltered_mixer(true, true);
    mixer.insert_packet(
        test_audio_packet(
            AudioSourceKind::System,
            started_at + Duration::from_millis(10),
            1,
            vec![1000; 960],
        ),
        &clock,
    );
    mixer.insert_packet(
        test_audio_packet(
            AudioSourceKind::Microphone,
            started_at + Duration::from_millis(20),
            1,
            vec![2000; 960],
        ),
        &clock,
    );
    let mut packet = test_audio_packet(
        AudioSourceKind::System,
        started_at + Duration::from_millis(30),
        2,
        vec![3000; 960],
    );
    packet.metadata.discontinuity = true;
    mixer.insert_packet(packet, &clock);
    assert_eq!(
        mix_audio_slot(mixer.slots.remove(&0).unwrap(), 960),
        vec![1000; 960]
    );
    assert_eq!(
        mix_audio_slot(mixer.slots.remove(&1).unwrap(), 960),
        vec![2000; 960]
    );
    assert_eq!(
        mix_audio_slot(mixer.slots.remove(&2).unwrap(), 960),
        vec![3000; 960]
    );
}

#[test]
fn live_audio_mixer_saturates_sources_and_bounds_future_slots() {
    let mut mixer = unfiltered_mixer(true, true);
    let writable = mixer.writable_audio_frames(Duration::ZERO);
    let samples = vec![24_000i16; 480 * 2];
    mixer.insert_samples(AudioSourceKind::System, 0, &samples, &writable);
    mixer.insert_samples(AudioSourceKind::Microphone, 0, &samples, &writable);
    let slot = mixer.slots.remove(&0).unwrap();
    let mixed = mix_audio_slot(slot, 480 * 2);
    assert!(mixed.iter().all(|sample| *sample == i16::MAX));

    mixer.insert_samples(AudioSourceKind::System, 48_000, &samples, &writable);
    assert!(mixer.slots.is_empty());
    assert_eq!(mixer.dropped_frames, 480);
}

#[test]
fn aligned_packets_transfer_their_pcm_buffer_directly_to_the_slot() {
    let origin = Instant::now();
    let now = origin + Duration::from_millis(AUDIO_SLOT_MS);
    let clock = RecordingClock::new(origin);
    let mut mixer = unfiltered_mixer(true, true);
    for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
        let packet = test_audio_packet(source, now, 1, vec![127; SLOT_SAMPLES]);
        let original = packet.data.as_ptr();
        mixer.insert_packet_at(packet, &clock, now);
        let slot = mixer.slots.get_mut(&0).unwrap();
        assert_eq!(slot.track(source).as_ref().unwrap().as_ptr(), original);
    }
}
