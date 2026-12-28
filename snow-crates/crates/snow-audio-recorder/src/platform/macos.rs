use crate::{
    AudioControlHandle, AudioFormat, AudioSourceStatus,
    backend::{
        AudioBackend, AudioRecorderEngine, DrainProgress, EngineEvent, drain_capture_sources,
        record_drain_error,
    },
    control::source_index,
    convert::{AudioConverter, ConvertedChunk, NativeAudioFormat, NativeSampleFormat},
    device::{AudioDeviceInfo, DeviceFlow},
    error::{AudioError, AudioResult},
    packet::{AudioEvent, AudioPacket, AudioPacketMetadata, AudioSourceKind},
    session::{AudioStreamConfig, StartedSource},
};
use snow_core::timestamp::{MediaTime, StreamTimestamp, TickFormat};
use snow_macos::{
    MacError,
    audio::{AudioSamples, SystemAudioStream},
    microphone::MicrophoneStream,
};
use std::time::{Duration, Instant};
pub(crate) struct MacAudioBackend;
fn map_error(e: MacError) -> AudioError {
    match e {
        MacError::PermissionDenied | MacError::MicrophonePermissionDenied => {
            AudioError::AccessDenied
        }
        MacError::TargetUnavailable => AudioError::DeviceLost,
        MacError::Canceled => AudioError::Canceled,
        MacError::Unsupported(_) | MacError::UnsupportedOs => {
            AudioError::BackendUnavailable(e.to_string())
        }
        other => AudioError::platform(anyhow::anyhow!(other)),
    }
}
impl AudioBackend for MacAudioBackend {
    fn enumerate_devices(&self, flow: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>> {
        if flow == DeviceFlow::Render {
            return Ok(vec![AudioDeviceInfo {
                id: "sck:system".into(),
                name: "System audio".into(),
                is_default: true,
                flow,
            }]);
        }
        Ok(snow_macos::microphone::input_devices()
            .map_err(map_error)?
            .into_iter()
            .map(|d| AudioDeviceInfo {
                id: d.uid,
                name: d.name,
                is_default: d.is_default,
                flow,
            })
            .collect())
    }
    fn create_engine(
        &self,
        config: AudioStreamConfig,
        control: &AudioControlHandle,
    ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
        let cancellation = config.cancellation.clone();
        Self::create_engine_impl(config, control).inspect_err(|_| {
            // Successful sources were dropped with the failed session. Preserve
            // classified failures, while stopping those that cannot deliver PCM.
            if cancellation.commit(|| control.mark_stopped()).is_err() {
                control.mark_stopped();
            }
        })
    }
}
impl MacAudioBackend {
    fn create_engine_impl(
        config: AudioStreamConfig,
        control: &AudioControlHandle,
    ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
        config.validate()?;
        let system = config.start_source(AudioSourceKind::System, control, |_| {
            SystemAudioStream::start_cancelable(config.cancellation.clone(), Duration::from_secs(5))
                .map_err(map_error)
        })?;
        let microphone = config.start_source(AudioSourceKind::Microphone, control, |uid| {
            MicrophoneStream::start_cancelable(uid, &config.cancellation).map_err(map_error)
        })?;
        if system.stream.is_none() && microphone.stream.is_none() {
            return Err(AudioError::DeviceUnavailable(
                "no audio source started".into(),
            ));
        }
        if config.cancellation.is_canceled() {
            return Err(AudioError::Canceled);
        }
        Ok(Box::new(Engine::new(config, system, microphone)))
    }
}

struct MicrophoneRetry {
    started_at: Instant,
    attempts: u32,
}

struct Engine {
    config: AudioStreamConfig,
    system: Option<SystemAudioStream>,
    microphone: Option<MicrophoneStream>,
    microphone_id: Option<String>,
    source_states: [AudioSourceStatus; 2],
    packets: [SourcePackets; 2],
    device_check_at: Instant,
    microphone_retry: Option<MicrophoneRetry>,
}

struct SourcePackets {
    source: AudioSourceKind,
    output: AudioFormat,
    converter: Option<(AudioFormat, AudioConverter)>,
    sequence: u64,
    capture_end: Option<Instant>,
    last_end: Option<(MediaTime, Instant)>,
    restarted: bool,
}

impl SourcePackets {
    fn new(source: AudioSourceKind, output: AudioFormat) -> Self {
        Self {
            source,
            output,
            converter: None,
            sequence: 0,
            capture_end: None,
            last_end: None,
            restarted: false,
        }
    }

    fn push_chunk(
        &mut self,
        chunk: ConvertedChunk,
        events: &mut Vec<AudioEvent>,
    ) -> AudioResult<()> {
        let (native_end, instant) = self.last_end.expect("converted input has a timestamp");
        let ticks = chunk.end_delay.as_nanos() * u128::from(native_end.timescale) / 1_000_000_000;
        let raw_end = i64::try_from(i128::from(native_end.value) - ticks as i128)
            .map_err(|_| AudioError::BufferOverflow)?;
        self.sequence = self.sequence.wrapping_add(1);
        events.push(AudioEvent::Packet(AudioPacket {
            source: self.source,
            format: self.output,
            frames: chunk.frames,
            data: chunk.samples,
            metadata: AudioPacketMetadata {
                sequence: self.sequence,
                capture_time_estimated: self.capture_end.is_none(),
                discontinuity: chunk.discontinuity,
                stream_timestamp: Some(StreamTimestamp {
                    instant: instant
                        .checked_sub(chunk.end_delay)
                        .ok_or(AudioError::BufferOverflow)?,
                    raw_os_ticks: Some(raw_end),
                    tick_format: TickFormat::Rational {
                        timescale: native_end.timescale,
                        domain: native_end.domain,
                        epoch: native_end.epoch,
                    },
                }),
                ..Default::default()
            },
        }));
        Ok(())
    }

    fn finish_segment(&mut self, events: &mut Vec<AudioEvent>) -> AudioResult<()> {
        if let Some((_, converter)) = &mut self.converter
            && let Some(tail) = converter.finish_capture_segment()?
        {
            self.push_chunk(tail, events)?;
        }
        Ok(())
    }

    fn packet(
        &mut self,
        samples: &[f32],
        input: AudioFormat,
        timestamp: MediaTime,
        gap: bool,
        events: &mut Vec<AudioEvent>,
    ) -> AudioResult<()> {
        let changed = self
            .converter
            .as_ref()
            .is_some_and(|(format, _)| *format != input);
        let gap = gap || self.restarted || changed;
        self.restarted = false;
        if gap {
            self.finish_segment(events)?;
        }
        if self.converter.is_none() || changed {
            input.validate()?;
            let converter = AudioConverter::new(
                NativeAudioFormat {
                    sample_rate: input.sample_rate,
                    channels: input.channels,
                    sample_format: NativeSampleFormat::F32,
                },
                self.output,
            )?;
            self.converter = Some((input, converter));
        }
        let frames = u32::try_from(samples.len() / usize::from(input.channels))
            .map_err(|_| AudioError::BufferOverflow)?;
        let duration = Duration::from_secs_f64(f64::from(frames) / f64::from(input.sample_rate));
        let end = timestamp
            .checked_add_duration(duration)
            .ok_or_else(|| AudioError::InvalidConfig("audio host timestamp overflow".into()))?;
        self.capture_end = snow_macos::time::host_time_to_instant(timestamp)
            .and_then(|time| time.checked_add(duration));
        self.last_end = Some((end, self.capture_end.unwrap_or_else(Instant::now)));
        // The converter borrows native macOS Float32 PCM synchronously.
        let bytes = unsafe {
            std::slice::from_raw_parts(
                samples.as_ptr().cast::<u8>(),
                std::mem::size_of_val(samples),
            )
        };
        let (_, converter) = self.converter.as_mut().unwrap();
        if let Some(chunk) = converter.convert_capture_chunk(bytes, frames, gap)? {
            self.push_chunk(chunk, events)?;
        }
        Ok(())
    }
}

impl Engine {
    fn new(
        config: AudioStreamConfig,
        system: StartedSource<SystemAudioStream>,
        microphone: StartedSource<MicrophoneStream>,
    ) -> Self {
        let packets = [
            SourcePackets::new(AudioSourceKind::System, config.system.output_format),
            SourcePackets::new(AudioSourceKind::Microphone, config.microphone.output_format),
        ];
        Self {
            config,
            system: system.stream,
            microphone: microphone.stream,
            microphone_id: microphone.device_id,
            source_states: [system.status, microphone.status],
            packets,
            device_check_at: Instant::now(),
            microphone_retry: None,
        }
    }
    fn refresh_microphone(&mut self) -> AudioResult<Option<AudioEvent>> {
        if self.device_check_at.elapsed() < Duration::from_millis(250) {
            return Ok(None);
        }
        self.device_check_at = Instant::now();
        if self.microphone.is_none() && self.microphone_retry.is_none() {
            return Ok(None);
        }
        if !snow_macos::microphone::microphone_authorized() {
            return Err(AudioError::AccessDenied);
        }
        if let Some(current) = &self.microphone
            && current.is_current().map_err(map_error)?
        {
            return Ok(None);
        }
        let old_device_id = self
            .microphone
            .as_ref()
            .map(|current| current.device_uid().to_owned());
        let begin = self
            .microphone_retry
            .as_ref()
            .map_or_else(Instant::now, |retry| retry.started_at);
        self.microphone.take();
        let stream = MicrophoneStream::start_cancelable(
            self.microphone_id.as_deref(),
            &self.config.cancellation,
        )
        .map_err(map_error)?;
        let new_device_id = stream.device_uid().to_owned();
        self.microphone = Some(stream);
        self.packets[source_index(AudioSourceKind::Microphone)].restarted = true;
        self.microphone_retry = None;
        self.source_states[1] = AudioSourceStatus::Ready;
        Ok(Some(AudioEvent::SourceRestarted {
            source: AudioSourceKind::Microphone,
            old_device_id,
            new_device_id,
            downtime: begin.elapsed(),
        }))
    }

    fn collect_source_event(
        &mut self,
        source: AudioSourceKind,
        result: AudioResult<Option<AudioEvent>>,
        events: &mut Vec<AudioEvent>,
    ) -> AudioResult<()> {
        let error = match result {
            Ok(event) => {
                events.extend(event);
                return Ok(());
            }
            Err(error) => error,
        };
        let required = match source {
            AudioSourceKind::System => self.config.system.required,
            AudioSourceKind::Microphone => self.config.microphone.required,
        };
        if self.config.cancellation.is_canceled() {
            return Err(AudioError::Canceled);
        }
        if required && source == AudioSourceKind::System {
            return Err(error);
        }

        let status = &mut self.source_states[source_index(source)];
        match source {
            AudioSourceKind::System => {
                self.system.take();
            }
            AudioSourceKind::Microphone => {
                self.microphone.take();
                if error.is_retryable() {
                    // A failed reopen has already retired the stream. Keep an explicit
                    // retry pending even for a required mic, or future polls skip it.
                    let retry = self
                        .microphone_retry
                        .get_or_insert_with(|| MicrophoneRetry {
                            started_at: Instant::now(),
                            attempts: 0,
                        });
                    if retry.attempts < self.config.restart_policy.max_attempts {
                        retry.attempts += 1;
                        *status = AudioSourceStatus::Reconnecting;
                        return Ok(());
                    }
                }
                self.microphone_retry = None;
            }
        }
        *status = if matches!(error, AudioError::AccessDenied) {
            AudioSourceStatus::PermissionDenied
        } else {
            AudioSourceStatus::Unavailable
        };
        if !required
            && self.source_states.iter().any(|status| {
                matches!(
                    status,
                    AudioSourceStatus::Ready | AudioSourceStatus::Reconnecting
                )
            })
        {
            return Ok(());
        }
        // The engine has exhausted its recovery options. Close the stream immediately.
        Err(if error.is_retryable() {
            AudioError::DeviceUnavailable(error.to_string())
        } else {
            error
        })
    }

    fn try_sample(
        &self,
        source: AudioSourceKind,
        final_pass: bool,
    ) -> AudioResult<Option<AudioSamples>> {
        let sample = match source {
            AudioSourceKind::System => self.system.as_ref().map(|s| s.next_samples(Duration::ZERO)),
            AudioSourceKind::Microphone => self.microphone.as_ref().map(|s| {
                if final_pass {
                    s.final_samples()
                } else {
                    s.next_samples(Duration::ZERO)
                }
            }),
        };
        match sample {
            Some(Ok(sample)) => Ok(Some(sample)),
            None | Some(Err(MacError::Timeout)) => Ok(None),
            Some(Err(error)) => Err(map_error(error)),
        }
    }

    fn convert_sample(
        &mut self,
        source: AudioSourceKind,
        sample: AudioSamples,
        events: &mut Vec<AudioEvent>,
    ) -> AudioResult<()> {
        self.packets[source_index(source)].packet(
            &sample.data,
            AudioFormat::new(sample.sample_rate, sample.channels),
            sample.timestamp,
            sample.discontinuity,
            events,
        )
    }

    fn read_pending(
        &mut self,
        source: AudioSourceKind,
        stopped_at: Instant,
        final_pass: bool,
        events: &mut Vec<AudioEvent>,
    ) -> AudioResult<DrainProgress> {
        // Alternate callback queues while waiting. At the deadline, consume only
        // the buffers already queued (and make one attempt to observe source errors).
        let limit = if final_pass {
            match source {
                AudioSourceKind::System => self.system.as_ref().map_or(0, |s| s.pending_samples()),
                AudioSourceKind::Microphone => {
                    self.microphone.as_ref().map_or(0, |s| s.pending_samples())
                }
            }
            .saturating_add(1)
        } else {
            1
        };
        for _ in 0..limit {
            if self.config.cancellation.is_canceled()
                || self.packets[source_index(source)]
                    .capture_end
                    .is_some_and(|end| end >= stopped_at)
            {
                return Ok(DrainProgress::Finished);
            }
            let Some(sample) = self.try_sample(source, final_pass)? else {
                return Ok(DrainProgress::Pending);
            };
            self.convert_sample(source, sample, events)?;
        }
        Ok(DrainProgress::Read)
    }
}
impl AudioRecorderEngine for Engine {
    fn source_states(&self) -> Option<[AudioSourceStatus; 2]> {
        Some(self.source_states)
    }
    fn drain_pending(&mut self, stopped_at: Instant) -> Vec<AudioEvent> {
        let mut events = Vec::new();
        // A tap may still be collecting the block that straddles Stop. Both sources
        // share one deadline; silent or disconnected devices cannot extend it.
        let deadline = stopped_at.min(Instant::now()) + crate::MAX_AUDIO_DELIVERY_DELAY;
        let cancellation = self.config.cancellation.clone();
        let mut terminal_errors = Vec::new();
        let wait = drain_capture_sources(
            [
                self.system.as_ref().map(|_| ()),
                self.microphone.as_ref().map(|_| ()),
            ],
            deadline,
            &cancellation,
            |source, final_pass| match self.read_pending(
                source,
                stopped_at,
                final_pass,
                &mut events,
            ) {
                Ok(progress) => progress,
                Err(error) => {
                    let required = match source {
                        AudioSourceKind::System => self.config.system.required,
                        AudioSourceKind::Microphone => self.config.microphone.required,
                    };
                    record_drain_error(
                        &mut self.source_states,
                        source,
                        required,
                        error,
                        &mut terminal_errors,
                    );
                    DrainProgress::Finished
                }
            },
            |_, timeout| {
                let _ = cancellation
                    .receiver()
                    .recv_timeout(timeout.min(Duration::from_millis(2)));
                Ok(())
            },
        );
        for packets in &mut self.packets {
            if let Err(error) = packets.finish_segment(&mut events) {
                terminal_errors.push(AudioEvent::Error(error));
            }
        }
        events.extend(terminal_errors);
        if let Err(error) = wait {
            events.push(AudioEvent::Error(error));
        }
        events
    }

    fn poll(&mut self, timeout: Duration) -> AudioResult<EngineEvent> {
        let deadline = Instant::now() + timeout;
        loop {
            if self.config.cancellation.is_canceled() {
                return Err(AudioError::Canceled);
            }
            let mut events = Vec::with_capacity(3);
            let refresh = self.refresh_microphone();
            if !matches!(refresh, Ok(None)) {
                self.packets[source_index(AudioSourceKind::Microphone)]
                    .finish_segment(&mut events)?;
            }
            self.collect_source_event(AudioSourceKind::Microphone, refresh, &mut events)?;
            for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
                let result = self
                    .try_sample(source, false)
                    .and_then(|sample| match sample {
                        Some(sample) => self.convert_sample(source, sample, &mut events),
                        None => Ok(()),
                    });
                if let Err(error) = result {
                    self.packets[source_index(source)].finish_segment(&mut events)?;
                    self.collect_source_event(source, Err(error), &mut events)?;
                }
            }
            if !events.is_empty() {
                return Ok(EngineEvent::Events(events));
            }
            if Instant::now() >= deadline {
                return Ok(EngineEvent::Idle);
            }
            std::thread::sleep(
                Duration::from_millis(2).min(deadline.saturating_duration_since(Instant::now())),
            );
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn engine_with_optional_sources() -> Engine {
        let mut config = AudioStreamConfig::default();
        config.system.required = false;
        config.microphone.required = false;
        fn ready<T>() -> StartedSource<T> {
            StartedSource {
                stream: None,
                device_id: None,
                status: AudioSourceStatus::Ready,
            }
        }
        Engine::new(config, ready(), ready())
    }

    #[test]
    fn microphone_warmup_keeps_sequence_and_gap_on_the_first_real_packet() {
        let mut source =
            SourcePackets::new(AudioSourceKind::Microphone, AudioFormat::new(48_000, 2));
        let input = AudioFormat::new(96_000, 1);
        let stamp = MediaTime {
            value: 0,
            timescale: 96_000,
            domain: snow_core::timestamp::ClockDomain::MacHostTime,
            epoch: 0,
        };
        let mut events = Vec::new();
        source
            .packet(&[0.5; 256], input, stamp, false, &mut events)
            .unwrap();
        source.restarted = true;
        let resumed = MediaTime {
            value: 9_600,
            ..stamp
        };
        source
            .packet(&[0.0], input, resumed, false, &mut events)
            .unwrap();
        source
            .packet(
                &[0.0; 255],
                input,
                MediaTime {
                    value: 9_601,
                    ..stamp
                },
                false,
                &mut events,
            )
            .unwrap();
        source
            .packet(
                &[0.25; 256],
                AudioFormat::new(48_000, 1),
                MediaTime {
                    value: 10_000,
                    ..stamp
                },
                false,
                &mut events,
            )
            .unwrap();
        source.finish_segment(&mut events).unwrap();
        let packets: Vec<_> = events
            .iter()
            .map(|event| match event {
                AudioEvent::Packet(packet) => packet,
                _ => panic!("expected PCM"),
            })
            .collect();
        assert_eq!(
            packets
                .iter()
                .map(|p| (p.frames, p.metadata.discontinuity))
                .collect::<Vec<_>>(),
            [
                (116, false),
                (12, false),
                (116, true),
                (12, false),
                (256, true)
            ]
        );
        for (index, packet) in packets.iter().enumerate() {
            assert_eq!(packet.metadata.sequence, index as u64 + 1);
        }
        assert!(packets[1].data.iter().all(|&s| s > 0));
        assert!(packets[2..4].iter().all(|p| p.data.iter().all(|&s| s == 0)));
        let ticks = |index: usize| {
            packets[index]
                .metadata
                .stream_timestamp
                .as_ref()
                .unwrap()
                .raw_os_ticks
                .unwrap()
        };
        assert!(ticks(1).abs_diff(256) <= 1);
        assert!(ticks(3).abs_diff(9_856) <= 1);
    }

    #[test]
    fn a_failed_optional_input_leaves_the_other_live_and_keeps_both_failure_reasons() {
        use AudioSourceKind::{Microphone, System};
        use AudioSourceStatus::{PermissionDenied, Ready, Unavailable};
        for (first, second, first_error, second_error, first_status) in [
            (
                Microphone,
                System,
                AudioError::AccessDenied,
                AudioError::DeviceLost,
                PermissionDenied,
            ),
            (
                System,
                Microphone,
                AudioError::DeviceLost,
                AudioError::AccessDenied,
                Unavailable,
            ),
        ] {
            let mut engine = engine_with_optional_sources();
            let mut events = Vec::new();
            engine
                .collect_source_event(first, Err(first_error), &mut events)
                .unwrap();
            assert_eq!(engine.source_states[source_index(first)], first_status);
            assert_eq!(engine.source_states[source_index(second)], Ready);

            let packet = AudioPacket {
                source: second,
                format: crate::AudioFormat::new(48_000, 2),
                frames: 1,
                data: vec![100, 100],
                metadata: Default::default(),
            };
            engine
                .collect_source_event(second, Ok(Some(AudioEvent::Packet(packet))), &mut events)
                .unwrap();
            assert!(
                matches!(events.as_slice(), [AudioEvent::Packet(packet)] if packet.source == second && packet.data == [100, 100])
            );

            let terminal = engine
                .collect_source_event(second, Err(second_error), &mut events)
                .unwrap_err();
            assert!(!terminal.is_retryable());
            let controls = AudioControlHandle::new();
            controls.set_source_status(System, engine.source_states[0]);
            controls.set_source_status(Microphone, engine.source_states[1]);
            controls.mark_error(&terminal);
            assert_eq!(controls.source_status(System), Unavailable);
            assert_eq!(controls.source_status(Microphone), PermissionDenied);
        }
    }

    #[test]
    fn optional_microphone_reconnect_is_bounded_and_keeps_system_audio_ready() {
        let mut engine = engine_with_optional_sources();
        engine.config.restart_policy.max_attempts = 2;
        for expected in [
            AudioSourceStatus::Reconnecting,
            AudioSourceStatus::Reconnecting,
            AudioSourceStatus::Unavailable,
        ] {
            engine
                .collect_source_event(
                    AudioSourceKind::Microphone,
                    Err(AudioError::DeviceLost),
                    &mut Vec::new(),
                )
                .unwrap();
            assert_eq!(engine.source_states, [AudioSourceStatus::Ready, expected]);
        }
        assert!(engine.microphone_retry.is_none());
    }

    #[test]
    fn missing_required_microphone_retries_the_same_input_then_fails() {
        let mut engine = engine_with_optional_sources();
        engine.config.microphone.required = true;
        engine.config.restart_policy.max_attempts = 1;
        engine.microphone_id = Some("pinned".into());
        let mut failed_reopen = || {
            engine.collect_source_event(
                AudioSourceKind::Microphone,
                Err(AudioError::DeviceLost),
                &mut Vec::new(),
            )
        };
        failed_reopen().unwrap();
        assert!(matches!(
            failed_reopen(),
            Err(AudioError::DeviceUnavailable(_))
        ));
        assert_eq!(engine.microphone_id.as_deref(), Some("pinned"));
        assert!(engine.microphone_retry.is_none());
        assert_eq!(
            engine.source_states,
            [AudioSourceStatus::Ready, AudioSourceStatus::Unavailable]
        );
    }

    #[test]
    fn required_input_failure_still_propagates() {
        let mut engine = engine_with_optional_sources();
        engine.config.microphone.required = true;
        assert!(matches!(
            engine.collect_source_event(
                AudioSourceKind::Microphone,
                Err(AudioError::AccessDenied),
                &mut Vec::new()
            ),
            Err(AudioError::AccessDenied)
        ));
    }

    #[test]
    fn optional_startup_retains_denied_and_unavailable_source_states() {
        let control = AudioControlHandle::new();
        control.initialize_sources(true, true);
        let mut config = AudioStreamConfig::default();
        config.microphone.required = false;
        config.system.required = false;
        let mic = config
            .start_source::<()>(AudioSourceKind::Microphone, &control, |_| {
                Err(map_error(MacError::MicrophonePermissionDenied))
            })
            .unwrap();
        let system = config
            .start_source::<()>(AudioSourceKind::System, &control, |_| {
                Err(map_error(MacError::TargetUnavailable))
            })
            .unwrap();
        assert!(mic.stream.is_none() && system.stream.is_none());
        assert_eq!(mic.status, AudioSourceStatus::PermissionDenied);
        assert_eq!(system.status, AudioSourceStatus::Unavailable);
        let levels = control.take_levels();
        assert_eq!(levels.system.status, system.status);
        assert_eq!(levels.microphone.status, mic.status);
    }

    #[test]
    fn preferred_microphone_fallback_publishes_only_the_final_startup_status() {
        let control = AudioControlHandle::new();
        control.initialize_sources(false, true);
        let config =
            AudioStreamConfig::for_sources(false, true, Some("offline"), Default::default());
        let result = config
            .start_source(AudioSourceKind::Microphone, &control, |uid| {
                if uid.is_some() {
                    return Err(map_error(MacError::TargetUnavailable));
                }
                assert_eq!(
                    control.take_levels().microphone.status,
                    AudioSourceStatus::Starting
                );
                Ok(())
            })
            .unwrap();
        assert_eq!(result.stream, Some(()));
        assert_eq!(result.device_id, None);
        assert_eq!(
            control.take_levels().microphone.status,
            AudioSourceStatus::Ready
        );
    }

    #[test]
    fn native_microphone_failure_is_classified_without_losing_required_error() {
        for required in [false, true] {
            let control = AudioControlHandle::new();
            control.initialize_sources(false, true);
            let mut config =
                AudioStreamConfig::for_sources(false, true, Some("usb"), Default::default());
            config.microphone.required = required;
            let result = config.start_source::<()>(AudioSourceKind::Microphone, &control, |uid| {
                assert_eq!(uid, Some("usb"));
                Err(map_error(MacError::Native {
                    domain: "com.apple.coreaudio.avfaudio".into(),
                    code: 0,
                    message: "microphone install-tap: hardware format mismatch".into(),
                }))
            });
            assert_eq!(
                control.take_levels().microphone.status,
                AudioSourceStatus::Unavailable
            );
            if required {
                let message = result.unwrap_err().to_string();
                assert!(message.contains("com.apple.coreaudio.avfaudio"));
                assert!(message.contains("install-tap: hardware format mismatch"));
            } else {
                assert!(result.unwrap().stream.is_none());
            }
        }
    }

    #[test]
    fn required_denial_propagates_and_disabled_source_never_starts() {
        let control = AudioControlHandle::new();
        control.initialize_sources(false, true);
        let config = AudioStreamConfig::for_sources(false, true, Some("usb"), Default::default());
        assert!(matches!(
            config.start_source::<()>(AudioSourceKind::Microphone, &control, |uid| {
                assert_eq!(uid, Some("usb"));
                Err(map_error(MacError::MicrophonePermissionDenied))
            }),
            Err(AudioError::AccessDenied)
        ));
        let disabled = config
            .start_source::<()>(AudioSourceKind::System, &control, |_| {
                panic!("disabled source must not invoke native creation")
            })
            .unwrap();
        assert!(disabled.stream.is_none());
        let levels = control.take_levels();
        assert_eq!(levels.system.status, AudioSourceStatus::Disabled);
        assert_eq!(
            levels.microphone.status,
            AudioSourceStatus::PermissionDenied
        );
    }

    #[test]
    fn cancellation_during_start_prevents_late_readiness_publication() {
        let control = AudioControlHandle::new();
        control.initialize_sources(false, true);
        let config = AudioStreamConfig::default();
        let result = config.start_source(AudioSourceKind::Microphone, &control, |_| {
            config.cancellation.cancel();
            control.mark_stopped();
            Ok(())
        });
        assert!(matches!(result, Err(AudioError::Canceled)));
        assert_eq!(
            control.take_levels().microphone.status,
            AudioSourceStatus::Stopped
        );
    }
}
