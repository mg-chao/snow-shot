use crate::{
    AudioControlHandle, AudioSourceStatus,
    backend::{AudioBackend, AudioRecorderEngine, EngineEvent},
    control::source_index,
    convert::{AudioConverter, NativeAudioFormat, NativeSampleFormat},
    device::{AudioDeviceInfo, DeviceFlow, DeviceSelector},
    error::{AudioError, AudioResult},
    packet::{AudioEvent, AudioPacket, AudioPacketMetadata, AudioSourceKind},
    session::{AudioStreamConfig, SourceConfig},
};
use snow_core::cancellation::CancellationToken;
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
fn selected_input<'a>(
    devices: &'a [snow_macos::microphone::InputDevice],
    selector: &DeviceSelector,
) -> AudioResult<&'a snow_macos::microphone::InputDevice> {
    devices
        .iter()
        .find(|device| match selector {
            DeviceSelector::DefaultCapture => device.is_default,
            DeviceSelector::Id(uid) => device.uid == *uid,
            _ => false,
        })
        .ok_or(AudioError::DeviceLost)
}
/// Classify the native result before optional-source errors are suppressed. The
/// publication is short and ordered against cancellation; native creation never
/// runs while holding the token's publication lock.
fn start_source<T>(
    source: AudioSourceKind,
    config: &SourceConfig,
    cancellation: &CancellationToken,
    control: Option<&AudioControlHandle>,
    status: &mut AudioSourceStatus,
    start: impl FnOnce() -> snow_macos::MacResult<T>,
) -> AudioResult<Option<T>> {
    let result = if !config.enabled {
        *status = AudioSourceStatus::Disabled;
        Ok(None)
    } else {
        match start() {
            Ok(stream) => {
                *status = AudioSourceStatus::Ready;
                Ok(Some(stream))
            }
            Err(error) => {
                *status = match error {
                    MacError::PermissionDenied | MacError::MicrophonePermissionDenied => {
                        AudioSourceStatus::PermissionDenied
                    }
                    MacError::Canceled => AudioSourceStatus::Stopped,
                    _ => AudioSourceStatus::Unavailable,
                };
                if config.required || matches!(error, MacError::Canceled) {
                    Err(map_error(error))
                } else {
                    Ok(None)
                }
            }
        }
    };
    if cancellation
        .commit(|| {
            if let Some(control) = control {
                control.set_source_status(source, *status);
            }
        })
        .is_err()
    {
        *status = AudioSourceStatus::Stopped;
        return Err(AudioError::Canceled);
    }
    result
}
impl AudioBackend for MacAudioBackend {
    fn enumerate_devices(&self, flow: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>> {
        if flow == DeviceFlow::Render {
            return Ok(vec![AudioDeviceInfo {
                id: "sck:system".into(),
                name: "System audio".into(),
                is_default: true,
                is_active: true,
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
                is_active: true,
                flow,
            })
            .collect())
    }
    fn create_engine(
        &self,
        config: AudioStreamConfig,
    ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
        Self::create_engine_impl(config, None)
    }
    fn create_engine_with_controls(
        &self,
        config: AudioStreamConfig,
        control: &AudioControlHandle,
    ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
        let cancellation = config.cancellation.clone();
        Self::create_engine_impl(config, Some(control)).inspect_err(|_| {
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
        control: Option<&AudioControlHandle>,
    ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
        config.validate()?;
        if config.system.enabled && !matches!(config.system.device, DeviceSelector::DefaultRender) {
            return Err(AudioError::InvalidConfig(
                "macOS system audio uses desktop playback, not a render device".into(),
            ));
        }
        let mut source_states = [AudioSourceStatus::Disabled; 2];
        let system = start_source(
            AudioSourceKind::System,
            &config.system,
            &config.cancellation,
            control,
            &mut source_states[0],
            || {
                SystemAudioStream::start_cancelable(
                    config.cancellation.clone(),
                    Duration::from_secs(5),
                )
            },
        )?;
        if config.cancellation.is_canceled() {
            return Err(AudioError::Canceled);
        }
        let uid = if config.microphone.enabled {
            match &config.microphone.device {
                DeviceSelector::DefaultCapture => None,
                DeviceSelector::Id(id) => Some(id.as_str()),
                _ => {
                    return Err(AudioError::InvalidConfig(
                        "invalid microphone selector".into(),
                    ));
                }
            }
        } else {
            None
        };
        let microphone = start_source(
            AudioSourceKind::Microphone,
            &config.microphone,
            &config.cancellation,
            control,
            &mut source_states[1],
            || MicrophoneStream::start_cancelable(uid, &config.cancellation),
        )?;
        if system.is_none() && microphone.is_none() {
            return Err(AudioError::DeviceUnavailable(
                "no audio source started".into(),
            ));
        }
        if config.cancellation.is_canceled() {
            return Err(AudioError::Canceled);
        }
        Ok(Box::new(Engine {
            config,
            system,
            microphone,
            source_states,
            converters: [None, None],
            formats: [None, None],
            sequence: [0, 0],
            device_check_at: Instant::now(),
            microphone_restarted: false,
            microphone_retry: None,
        }))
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
    source_states: [AudioSourceStatus; 2],
    converters: [Option<AudioConverter>; 2],
    formats: [Option<(u32, u16)>; 2],
    sequence: [u64; 2],
    device_check_at: Instant,
    microphone_restarted: bool,
    microphone_retry: Option<MicrophoneRetry>,
}
impl Engine {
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
        let devices = snow_macos::microphone::input_devices().map_err(map_error)?;
        let selected = selected_input(&devices, &self.config.microphone.device)?;
        if self
            .microphone
            .as_ref()
            .is_some_and(|current| current.device_uid() == selected.uid && current.is_running())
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
        self.microphone = Some(
            MicrophoneStream::start_cancelable(Some(&selected.uid), &self.config.cancellation)
                .map_err(map_error)?,
        );
        self.formats[1] = None;
        self.converters[1] = None;
        self.microphone_restarted = true;
        self.microphone_retry = None;
        self.source_states[1] = AudioSourceStatus::Ready;
        Ok(Some(AudioEvent::SourceRestarted {
            source: AudioSourceKind::Microphone,
            old_device_id,
            new_device_id: selected.uid.clone(),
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
        if required {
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
                    // The periodic device check can try another input while system PCM flows.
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
        if self.source_states.iter().any(|status| {
            matches!(
                status,
                AudioSourceStatus::Ready | AudioSourceStatus::Reconnecting
            )
        }) {
            return Ok(());
        }
        // The engine has exhausted its recovery options. Close the stream immediately.
        Err(if error.is_retryable() {
            AudioError::DeviceUnavailable(error.to_string())
        } else {
            error
        })
    }

    fn packet(&mut self, input: AudioSamples, index: usize) -> AudioResult<AudioEvent> {
        let output = if index == 0 {
            self.config.system.output_format
        } else {
            self.config.microphone.output_format
        };
        if self.formats[index] != Some((input.sample_rate, input.channels)) {
            self.converters[index] = Some(AudioConverter::new(
                NativeAudioFormat {
                    sample_rate: input.sample_rate,
                    channels: input.channels,
                    sample_format: NativeSampleFormat::F32,
                },
                output,
            )?);
            self.formats[index] = Some((input.sample_rate, input.channels));
        }
        let source_frames = input.data.len() / usize::from(input.channels);
        let bytes = unsafe {
            std::slice::from_raw_parts(input.data.as_ptr().cast::<u8>(), input.data.len() * 4)
        };
        let data = self.converters[index]
            .as_mut()
            .unwrap()
            .convert_chunk(bytes, source_frames as u32)?;
        let frames = data.len() / usize::from(output.channels);
        let source_duration =
            Duration::from_secs_f64(source_frames as f64 / f64::from(input.sample_rate));
        let capture_time = snow_macos::time::host_time_to_instant(input.timestamp)
            .and_then(|time| time.checked_add(source_duration));
        let end = input
            .timestamp
            .checked_add_duration(source_duration)
            .ok_or_else(|| AudioError::InvalidConfig("audio host timestamp overflow".into()))?;
        self.sequence[index] = self.sequence[index].wrapping_add(1);
        let mut metadata = AudioPacketMetadata {
            sequence: self.sequence[index],
            capture_time_estimated: capture_time.is_none(),
            discontinuity: input.discontinuity
                || (index == 1 && std::mem::take(&mut self.microphone_restarted)),
            ..Default::default()
        };
        metadata.stream_timestamp = Some(snow_core::timestamp::StreamTimestamp {
            instant: capture_time.unwrap_or_else(Instant::now),
            raw_os_ticks: Some(end.value),
            tick_format: snow_core::timestamp::TickFormat::Rational {
                timescale: end.timescale,
                domain: end.domain,
                epoch: end.epoch,
            },
        });
        Ok(AudioEvent::Packet(AudioPacket {
            source: if index == 0 {
                AudioSourceKind::System
            } else {
                AudioSourceKind::Microphone
            },
            format: output,
            frames: frames as u32,
            data,
            metadata,
        }))
    }
}
impl AudioRecorderEngine for Engine {
    fn source_states(&self) -> Option<[AudioSourceStatus; 2]> {
        Some(self.source_states)
    }
    fn poll(&mut self, timeout: Duration) -> AudioResult<EngineEvent> {
        let deadline = Instant::now() + timeout;
        loop {
            if self.config.cancellation.is_canceled() {
                return Err(AudioError::Canceled);
            }
            let mut events = Vec::with_capacity(3);
            let refresh = self.refresh_microphone();
            self.collect_source_event(AudioSourceKind::Microphone, refresh, &mut events)?;
            for source in [AudioSourceKind::System, AudioSourceKind::Microphone] {
                let samples = match source {
                    AudioSourceKind::System => {
                        self.system.as_ref().map(|s| s.next_samples(Duration::ZERO))
                    }
                    AudioSourceKind::Microphone => self
                        .microphone
                        .as_ref()
                        .map(|s| s.next_samples(Duration::ZERO)),
                };
                let result = match samples {
                    Some(Ok(sample)) => self.packet(sample, source_index(source)).map(Some),
                    Some(Err(MacError::Timeout)) | None => Ok(None),
                    Some(Err(error)) => Err(map_error(error)),
                };
                self.collect_source_event(source, result, &mut events)?;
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
        Engine {
            config,
            system: None,
            microphone: None,
            source_states: [AudioSourceStatus::Ready; 2],
            converters: [None, None],
            formats: [None, None],
            sequence: [0, 0],
            device_check_at: Instant::now(),
            microphone_restarted: false,
            microphone_retry: None,
        }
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
        let cancellation = CancellationToken::default();
        let mut config = SourceConfig::default_microphone();
        config.required = false;
        let mut status = AudioSourceStatus::Starting;
        assert!(
            start_source::<()>(
                AudioSourceKind::Microphone,
                &config,
                &cancellation,
                Some(&control),
                &mut status,
                || Err(MacError::MicrophonePermissionDenied),
            )
            .unwrap()
            .is_none()
        );
        assert_eq!(status, AudioSourceStatus::PermissionDenied);
        assert_eq!(
            control.take_levels().microphone.status,
            AudioSourceStatus::PermissionDenied
        );
        assert!(
            start_source::<()>(
                AudioSourceKind::System,
                &config,
                &cancellation,
                Some(&control),
                &mut status,
                || Err(MacError::TargetUnavailable),
            )
            .unwrap()
            .is_none()
        );
        assert_eq!(status, AudioSourceStatus::Unavailable);
        let levels = control.take_levels();
        assert_eq!(levels.system.status, AudioSourceStatus::Unavailable);
        assert_eq!(
            levels.microphone.status,
            AudioSourceStatus::PermissionDenied
        );
    }

    #[test]
    fn native_microphone_failure_is_classified_without_losing_required_error() {
        for required in [false, true] {
            let control = AudioControlHandle::new();
            control.initialize_sources(false, true);
            let mut config = SourceConfig::default_microphone();
            config.required = required;
            let mut status = AudioSourceStatus::Starting;
            let result = start_source::<()>(
                AudioSourceKind::Microphone,
                &config,
                &CancellationToken::default(),
                Some(&control),
                &mut status,
                || {
                    Err(MacError::Native {
                        domain: "com.apple.coreaudio.avfaudio".into(),
                        code: 0,
                        message: "microphone install-tap: hardware format mismatch".into(),
                    })
                },
            );
            assert_eq!(status, AudioSourceStatus::Unavailable);
            assert_eq!(
                control.take_levels().microphone.status,
                AudioSourceStatus::Unavailable
            );
            if required {
                let message = result.unwrap_err().to_string();
                assert!(message.contains("com.apple.coreaudio.avfaudio"));
                assert!(message.contains("install-tap: hardware format mismatch"));
            } else {
                assert!(result.unwrap().is_none());
            }
        }
    }

    #[test]
    fn required_denial_propagates_and_disabled_source_never_starts() {
        let control = AudioControlHandle::new();
        control.initialize_sources(false, true);
        let cancellation = CancellationToken::default();
        let mut config = SourceConfig::default_microphone();
        let mut status = AudioSourceStatus::Starting;
        assert!(matches!(
            start_source::<()>(
                AudioSourceKind::Microphone,
                &config,
                &cancellation,
                Some(&control),
                &mut status,
                || Err(MacError::MicrophonePermissionDenied),
            ),
            Err(AudioError::AccessDenied)
        ));
        assert_eq!(status, AudioSourceStatus::PermissionDenied);
        config.enabled = false;
        assert!(
            start_source::<()>(
                AudioSourceKind::System,
                &config,
                &cancellation,
                Some(&control),
                &mut status,
                || panic!("disabled source must not invoke native creation"),
            )
            .unwrap()
            .is_none()
        );
        let levels = control.take_levels();
        assert_eq!(status, AudioSourceStatus::Disabled);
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
        let cancellation = CancellationToken::default();
        let mut status = AudioSourceStatus::Starting;
        let result = start_source(
            AudioSourceKind::Microphone,
            &SourceConfig::default_microphone(),
            &cancellation,
            Some(&control),
            &mut status,
            || {
                cancellation.cancel();
                control.mark_stopped();
                Ok(())
            },
        );
        assert!(matches!(result, Err(AudioError::Canceled)));
        assert_eq!(status, AudioSourceStatus::Stopped);
        assert_eq!(
            control.take_levels().microphone.status,
            AudioSourceStatus::Stopped
        );
    }

    #[test]
    fn default_device_changes_but_explicit_selection_never_retargets() {
        let devices = vec![snow_macos::microphone::InputDevice {
            id: 4,
            uid: "replacement".into(),
            name: "Input".into(),
            is_default: true,
        }];
        assert_eq!(
            selected_input(&devices, &DeviceSelector::DefaultCapture)
                .unwrap()
                .uid,
            "replacement"
        );
        assert!(matches!(
            selected_input(&devices, &DeviceSelector::Id("removed".into())),
            Err(AudioError::DeviceLost)
        ));
        assert!(matches!(
            selected_input(&[], &DeviceSelector::DefaultCapture),
            Err(AudioError::DeviceLost)
        ));
    }
}
