//! Audio capture shared by the Windows and macOS direct session workers.
use super::*;
use crate::error::{AudioInputFailure, AudioInputIssue};
use snow_audio_recorder::AudioError;
use snow_recording_export::streaming::{AudioOnlyEncoder, StreamingEncoderReport};

pub(crate) struct AudioWorker {
    pub controls: AudioControlHandle,
    pub state: Arc<AtomicU8>,
    pub control_clock: Arc<Mutex<Option<RecordingClock>>>,
    pub stop_boundary: Arc<OnceLock<Instant>>,
    pub cancellation: CancellationToken,
}

impl AudioWorker {
    pub(crate) fn start<T: Send + 'static>(
        self,
        config: DirectRecordingConfig,
        report: impl FnOnce(StreamingEncoderReport) -> T + Send + 'static,
    ) -> Result<(Sender<ControlCommand>, JoinHandle<Result<T>>)> {
        let (sender, commands) = crossbeam_channel::bounded(CONTROL_QUEUE_DEPTH);
        let (ready, started) = std::sync::mpsc::sync_channel(1);
        let worker = std::thread::Builder::new()
            .name("snow-audio-recording".into())
            .spawn(move || {
                snow_core::qos::apply_current_thread();
                let result = AudioSession::new()
                    .map_err(|cause| {
                        inputs_failure(&config.audio, &self.controls, Some(cause), false)
                    })
                    .map_err(ScreenRecorderError::from)
                    .and_then(|session| self.record(&session, &config, commands, ready));
                self.controls.mark_stopped();
                self.state
                    .store(state_to_u8(RecordingState::Stopped), Ordering::Release);
                result.map(report)
            })?;
        let worker = crate::worker_startup::started_worker(
            worker,
            started.recv().is_ok(),
            "audio recording",
        )?;
        Ok((sender, worker))
    }

    fn record(
        &self,
        session: &AudioSession,
        config: &DirectRecordingConfig,
        commands: Receiver<ControlCommand>,
        ready: std::sync::mpsc::SyncSender<()>,
    ) -> Result<StreamingEncoderReport> {
        // Coalesce notifications. Read current status after waking, even when two devices change together.
        let (notify, changes) = crossbeam_channel::bounded(1);
        let controls = self.controls.with_status_observer(move || {
            let _ = notify.try_send(());
        });
        let stream = open_sources(
            session,
            &config.audio,
            &controls,
            &changes,
            &self.cancellation,
        )?;
        let mut encoder = AudioOnlyEncoder::create(&config.streaming_config())?;
        let clock = RecordingClock::new(Instant::now());
        stream.follow_recording_clock(&clock);
        *self.control_clock.lock().unwrap_or_else(|e| e.into_inner()) = Some(clock.clone());
        let mut mixer = LiveAudioMixer::new(config.audio.clone());
        self.cancellation
            .commit(|| {
                encoder.retain_failed_output();
                self.state
                    .store(state_to_u8(RecordingState::Running), Ordering::Release);
                let _ = ready.send(());
            })
            .map_err(|_| ScreenRecorderError::ExportCanceled)?;
        let mut device_error = None;
        let mut paused = false;
        let tick = crossbeam_channel::tick(Duration::from_millis(AUDIO_SLOT_MS));
        let idle = crossbeam_channel::never();
        let (endpoint, unexpected_end) = loop {
            if self.cancellation.is_canceled() {
                return Err(ScreenRecorderError::ExportCanceled);
            }
            if let Some(at) = self.stop_boundary.get().copied() {
                break (
                    at,
                    !stream.is_running()
                        || selected_statuses(&config.audio, &controls).all(terminal),
                );
            }
            let mut ended = false;
            while let Ok(event) = stream.try_recv() {
                match event {
                    AudioEvent::StreamEnded => ended = true,
                    AudioEvent::Error(error) => device_error = Some(error),
                    event => mixer.push_event(event, &clock),
                }
            }
            if ended
                || !stream.is_running()
                || selected_statuses(&config.audio, &controls).all(terminal)
            {
                break (Instant::now(), true);
            }
            if !paused {
                let duration = clock.active_elapsed_duration(Instant::now());
                if let Err(error) = emit(&mut mixer, &mut encoder, duration, false) {
                    return Err(encoder
                        .preserve_failure(
                            duration.as_micros() as u64,
                            error.to_string(),
                            &self.cancellation,
                        )
                        .into());
                }
            }
            // While paused only a device or controller transition requires work.
            let timer = if paused { &idle } else { &tick };
            crossbeam_channel::select_biased! {
                recv(self.cancellation.receiver()) -> _ => return Err(ScreenRecorderError::ExportCanceled),
                recv(commands) -> command => match command {
                    Ok(ControlCommand::Pause(_)) => paused = true,
                    Ok(ControlCommand::Resume(_)) => paused = false,
                    Ok(ControlCommand::Cancel) | Err(_) => return Err(ScreenRecorderError::ExportCanceled),
                    _ => {}
                },
                recv(changes) -> _ => {},
                recv(timer) -> _ => {},
            }
        };
        // Stop freezes the clock before joining the device. Keep queued PCM with capture
        // timestamps before the boundary, including packets delivered during shutdown.
        for event in stream.stop_and_drain_at(endpoint) {
            match event {
                AudioEvent::Error(error) => device_error = Some(error),
                event => mixer.push_event(event, &clock),
            }
        }
        if self.cancellation.is_canceled() {
            return Err(ScreenRecorderError::ExportCanceled);
        }
        let duration = clock.active_elapsed_duration(endpoint);
        if let Err(error) = emit(&mut mixer, &mut encoder, duration, true) {
            return Err(encoder
                .preserve_failure(
                    duration.as_micros() as u64,
                    error.to_string(),
                    &self.cancellation,
                )
                .into());
        }
        let report = encoder.finish(duration.as_micros() as u64, Some(&self.cancellation))?;
        // A requested shutdown marks healthy inputs Stopped. An actual device failure
        // retains its reason, including one that raced with the final drain.
        let all_failed = selected_statuses(&config.audio, &controls).all(|status| {
            matches!(
                status,
                AudioSourceStatus::PermissionDenied | AudioSourceStatus::Unavailable
            )
        });
        if unexpected_end || all_failed {
            let mut failure = inputs_failure(&config.audio, &controls, device_error, false);
            failure.saved_path = Some(config.output_path.clone());
            return Err(failure.into());
        }
        Ok(report)
    }
}

fn emit(
    mixer: &mut LiveAudioMixer,
    encoder: &mut AudioOnlyEncoder,
    duration: Duration,
    flush: bool,
) -> Result<()> {
    mixer.emit_ready_with(duration, flush, |id, ms, pcm| {
        encoder
            .push(id, ms * u64::from(AUDIO_SAMPLE_RATE) / 1000, pcm)
            .map_err(Into::into)
    })
}

fn selected_statuses<'a>(
    config: &RecordingAudioConfig,
    controls: &'a AudioControlHandle,
) -> impl Iterator<Item = AudioSourceStatus> + 'a {
    [
        (config.system, AudioSourceKind::System),
        (config.microphone, AudioSourceKind::Microphone),
    ]
    .into_iter()
    .filter(|(selected, _)| *selected)
    .map(|(_, source)| controls.source_status(source))
}

fn terminal(status: AudioSourceStatus) -> bool {
    matches!(
        status,
        AudioSourceStatus::Unavailable
            | AudioSourceStatus::PermissionDenied
            | AudioSourceStatus::Stopped
    )
}

fn inputs_failure(
    config: &RecordingAudioConfig,
    controls: &AudioControlHandle,
    cause: Option<AudioError>,
    timed_out: bool,
) -> AudioInputFailure {
    let reason = |selected: bool, source| {
        if !selected {
            return None;
        }
        Some(match controls.source_status(source) {
            AudioSourceStatus::Ready => return None,
            AudioSourceStatus::PermissionDenied => AudioInputIssue::PermissionDenied,
            AudioSourceStatus::Unavailable => AudioInputIssue::Unavailable,
            _ if matches!(cause, Some(AudioError::AccessDenied)) => {
                AudioInputIssue::PermissionDenied
            }
            _ if timed_out => AudioInputIssue::TimedOut,
            _ => AudioInputIssue::Unavailable,
        })
    };
    AudioInputFailure {
        system: reason(config.system, AudioSourceKind::System),
        microphone: reason(config.microphone, AudioSourceKind::Microphone),
        cause,
        saved_path: None,
    }
}

fn open_sources(
    session: &AudioSession,
    config: &RecordingAudioConfig,
    controls: &AudioControlHandle,
    changes: &Receiver<()>,
    cancellation: &CancellationToken,
) -> Result<AudioStreamHandle> {
    // Let both devices report their own startup result before admitting the recording.
    let options = config.stream_config(cancellation, AudioStartup::ReportEach);
    let stream = session
        .start_streaming_with_controls(options, controls.clone())
        .map_err(|cause| inputs_failure(config, controls, Some(cause), false))?;
    let deadline = Instant::now() + Duration::from_secs(10);
    loop {
        if cancellation.is_canceled() {
            return Err(ScreenRecorderError::ExportCanceled);
        }
        let timed_out = Instant::now() >= deadline;
        let settled = selected_statuses(config, controls)
            .all(|s| s == AudioSourceStatus::Ready || terminal(s));
        if !stream.is_running()
            || timed_out
            || (settled && selected_statuses(config, controls).any(terminal))
        {
            let mut failure = inputs_failure(config, controls, None, timed_out);
            failure.cause = stream
                .stop_and_drain()
                .into_iter()
                .find_map(|event| match event {
                    AudioEvent::Error(error) => Some(error),
                    _ => None,
                });
            return Err(failure.into());
        }
        if selected_statuses(config, controls).all(|s| s == AudioSourceStatus::Ready) {
            return Ok(stream);
        }
        crossbeam_channel::select! {
            recv(changes) -> _ => {},
            recv(cancellation.receiver()) -> _ => return Err(ScreenRecorderError::ExportCanceled),
            default(deadline.saturating_duration_since(Instant::now())) => {}
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use snow_audio_recorder::{
        AudioDeviceInfo, AudioResult, DeviceFlow,
        backend::{AudioBackend, AudioRecorderEngine, EngineEvent},
    };

    struct SilentEndpoints([AudioSourceStatus; 2]);
    impl AudioRecorderEngine for SilentEndpoints {
        fn poll(&mut self, _: Duration) -> AudioResult<EngineEvent> {
            std::thread::sleep(Duration::from_millis(1));
            Ok(EngineEvent::Idle)
        }
        fn source_states(&self) -> Option<[AudioSourceStatus; 2]> {
            Some(self.0)
        }
    }
    impl AudioBackend for SilentEndpoints {
        fn enumerate_devices(&self, _: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>> {
            Ok(vec![])
        }
        fn create_engine(
            &self,
            config: AudioStreamConfig,
            _: &snow_audio_recorder::AudioControlHandle,
        ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
            use snow_audio_recorder::MicrophoneSelection;
            let expected = if config.microphone.enabled {
                MicrophoneSelection::Preferred("usb".into())
            } else {
                MicrophoneSelection::Default
            };
            assert_eq!(config.microphone_selection, expected);
            Ok(Box::new(SilentEndpoints(self.0)))
        }
    }

    #[test]
    fn m4a_requires_every_selected_device_to_open_even_before_pcm_arrives() {
        use AudioInputIssue::{PermissionDenied as Denied, Unavailable as Missing};
        use AudioSourceStatus::{Disabled, PermissionDenied, Ready, Unavailable};
        for (states, expected) in [
            ([Ready, Disabled], None),
            ([Disabled, Ready], None),
            ([Ready, Ready], None),
            ([Ready, PermissionDenied], Some((None, Some(Denied)))),
            ([Unavailable, Ready], Some((Some(Missing), None))),
            (
                [Unavailable, PermissionDenied],
                Some((Some(Missing), Some(Denied))),
            ),
        ] {
            let session = AudioSession::builder()
                .with_backend(Arc::new(SilentEndpoints(states)))
                .build()
                .unwrap();
            let config = RecordingAudioConfig {
                system: states[0] != Disabled,
                microphone: states[1] != Disabled,
                microphone_device_id: Some("usb".into()),
                ..Default::default()
            };
            let (tx, rx) = crossbeam_channel::bounded(1);
            let controls = AudioControlHandle::new().with_status_observer(move || {
                let _ = tx.try_send(());
            });
            match open_sources(
                &session,
                &config,
                &controls,
                &rx,
                &CancellationToken::default(),
            ) {
                Err(ScreenRecorderError::AudioInput(failure)) => {
                    assert_eq!(Some((failure.system, failure.microphone)), expected)
                }
                result => assert!(result.is_ok() && expected.is_none()),
            }
        }
    }
    struct ControlledDevice {
        events: Receiver<AudioResult<EngineEvent>>,
        shutdown: Option<(Sender<()>, Receiver<()>)>,
        statuses: Arc<Mutex<[AudioSourceStatus; 2]>>,
    }

    impl AudioRecorderEngine for ControlledDevice {
        fn poll(&mut self, timeout: Duration) -> AudioResult<EngineEvent> {
            self.events
                .recv_timeout(timeout)
                .unwrap_or(Ok(EngineEvent::Idle))
        }
        fn source_states(&self) -> Option<[AudioSourceStatus; 2]> {
            Some(*self.statuses.lock().unwrap())
        }
    }

    impl Drop for ControlledDevice {
        fn drop(&mut self) {
            if let Some((entered, release)) = self.shutdown.take() {
                entered.send(()).unwrap();
                release.recv_timeout(Duration::from_secs(5)).unwrap();
            }
        }
    }

    struct TestBackend(Mutex<Option<ControlledDevice>>);
    impl AudioBackend for TestBackend {
        fn enumerate_devices(&self, _: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>> {
            Ok(vec![])
        }
        fn create_engine(
            &self,
            _: AudioStreamConfig,
            _: &snow_audio_recorder::AudioControlHandle,
        ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
            Ok(Box::new(self.0.lock().unwrap().take().unwrap()))
        }
    }

    fn with_test_recording(
        path: &std::path::Path,
        device: ControlledDevice,
        exercise: impl FnOnce(&AudioWorker, &Sender<ControlCommand>),
    ) -> Result<StreamingEncoderReport> {
        let worker = AudioWorker {
            controls: AudioControlHandle::new(),
            state: Default::default(),
            control_clock: Default::default(),
            stop_boundary: Default::default(),
            cancellation: Default::default(),
        };
        let system = device.statuses.lock().unwrap()[0] != AudioSourceStatus::Disabled;
        let session = AudioSession::builder()
            .with_backend(Arc::new(TestBackend(Mutex::new(Some(device)))))
            .build()
            .unwrap();
        let mut config = DirectRecordingConfig::audio_only(path.into());
        config.audio.system = system;
        config.audio.microphone = true;
        let (ready, started) = std::sync::mpsc::sync_channel(1);
        let (tx, rx) = crossbeam_channel::bounded(2);
        let (done, finished) = crossbeam_channel::bounded(1);
        std::thread::scope(|scope| {
            let task = scope.spawn(|| {
                let result = worker.record(&session, &config, rx, ready);
                let _ = done.send(());
                result
            });
            started.recv_timeout(Duration::from_secs(5)).unwrap();
            // A complete AAC packet makes the retained prefix independently decodable.
            std::thread::sleep(Duration::from_millis(30));
            exercise(&worker, &tx);
            if finished.recv_timeout(Duration::from_secs(5)).is_err() {
                worker.cancellation.cancel();
                panic!("audio worker did not finalize");
            }
            task.join().unwrap()
        })
    }

    #[test]
    fn m4a_terminal_device_failure_while_paused_returns_a_readable_prefix() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("partial.m4a");
        let (send, events) = crossbeam_channel::bounded(4);
        send.send(Ok(EngineEvent::Idle)).unwrap();
        let result = with_test_recording(
            &path,
            ControlledDevice {
                statuses: Arc::new(Mutex::new([
                    AudioSourceStatus::Disabled,
                    AudioSourceStatus::Ready,
                ])),
                events,
                shutdown: None,
            },
            |worker, tx| {
                // Paused meters still poll the device and can observe a terminal error.
                worker
                    .controls
                    .set_metering(AudioSourceKind::Microphone, true);
                let packet = AudioPacket {
                    source: AudioSourceKind::Microphone,
                    format: AudioFormat::new(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS),
                    frames: 480,
                    data: vec![8000; 960],
                    metadata: snow_audio_recorder::AudioPacketMetadata {
                        stream_timestamp: Some(snow_core::timestamp::StreamTimestamp {
                            instant: Instant::now(),
                            raw_os_ticks: None,
                            tick_format: snow_core::timestamp::TickFormat::Hns100,
                        }),
                        ..Default::default()
                    },
                };
                send.send(Ok(EngineEvent::Events(vec![AudioEvent::Packet(packet)])))
                    .unwrap();
                let deadline = Instant::now() + Duration::from_secs(5);
                loop {
                    let input = worker.controls.take_levels().microphone;
                    if input.peak > 0.0 {
                        assert_eq!(input.peak, 8000.0 / 32768.0, "meter precedes denoising");
                        assert!(!input.clipped);
                        break;
                    }
                    assert!(Instant::now() < deadline, "device did not deliver PCM");
                    std::thread::yield_now();
                }
                let at = Instant::now();
                worker
                    .control_clock
                    .lock()
                    .unwrap()
                    .as_ref()
                    .unwrap()
                    .controller()
                    .mark_pause(at);
                tx.send(ControlCommand::Pause(at)).unwrap();
                send.send(Err(AudioError::AccessDenied)).unwrap();
            },
        );
        let Err(ScreenRecorderError::AudioInput(failure)) = result else {
            panic!("expected input failure")
        };
        assert_eq!(failure.microphone, Some(AudioInputIssue::PermissionDenied));
        assert_eq!(failure.system, None);
        assert_eq!(failure.saved_path.as_deref(), Some(path.as_path()));
        let mut config = DirectRecordingConfig::audio_only(path.clone());
        config.audio.microphone = true;
        let source =
            snow_recording_export::clip::ClipSource::open(&path, config.streaming_config())
                .unwrap();
        assert!(source.duration_us > 0 && source.frame_count() > 0);
        let mut reader = snow_recording_export::clip::AudioReader::open(&source).unwrap();
        let frames = (source.duration_us * 48_000 / 1_000_000) as usize;
        let pcm = reader
            .read(0, frames, &CancellationToken::default())
            .unwrap();
        assert!(
            pcm[0].iter().any(|s| s.unsigned_abs() > 500),
            "the captured prefix must contain device audio"
        );
    }

    #[test]
    fn m4a_reconnect_preserves_the_timeline_and_a_surviving_input_keeps_recording() {
        use AudioSourceStatus::{Ready, Reconnecting, Unavailable};
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("surviving-source.m4a");
        let (send, events) = crossbeam_channel::bounded(1);
        send.send(Ok(EngineEvent::Idle)).unwrap();
        let statuses = Arc::new(Mutex::new([Ready, Ready]));
        let device = ControlledDevice {
            events,
            statuses: statuses.clone(),
            shutdown: None,
        };
        let result = with_test_recording(&path, device, |worker, tx| {
            send.send(Ok(EngineEvent::Events(vec![AudioEvent::Error(
                AudioError::DeviceLost,
            )])))
            .unwrap();
            for state in [Reconnecting, Ready, Unavailable] {
                statuses.lock().unwrap()[1] = state;
                send.send(Ok(EngineEvent::Idle)).unwrap();
                let deadline = Instant::now() + Duration::from_secs(5);
                while worker.controls.source_status(AudioSourceKind::Microphone) != state {
                    assert!(Instant::now() < deadline, "device status was not delivered");
                    std::thread::yield_now();
                }
            }
            let at = Instant::now();
            worker.stop_boundary.set(at).unwrap();
            tx.send(ControlCommand::Stop(at)).unwrap();
        })
        .unwrap();
        assert!(result.encoded_audio_frames > 0);
        assert!(path.is_file());
    }

    #[test]
    fn m4a_cancellation_during_device_shutdown_discards_only_the_new_recording() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("output.m4a");
        std::fs::write(&path, b"previous recording").unwrap();
        let (send, events) = crossbeam_channel::bounded(1);
        send.send(Ok(EngineEvent::Idle)).unwrap();
        let (entered, draining) = crossbeam_channel::bounded(1);
        let (resume, release) = crossbeam_channel::bounded(1);
        let result = with_test_recording(
            &path,
            ControlledDevice {
                statuses: Arc::new(Mutex::new([
                    AudioSourceStatus::Disabled,
                    AudioSourceStatus::Ready,
                ])),
                events,
                shutdown: Some((entered, release)),
            },
            |worker, tx| {
                let at = Instant::now();
                worker.stop_boundary.set(at).unwrap();
                tx.send(ControlCommand::Stop(at)).unwrap();
                draining.recv_timeout(Duration::from_secs(5)).unwrap();
                worker.cancellation.cancel();
                resume.send(()).unwrap();
            },
        );
        assert!(matches!(result, Err(ScreenRecorderError::ExportCanceled)));
        assert_eq!(std::fs::read(&path).unwrap(), b"previous recording");
        assert_eq!(directory.path().read_dir().unwrap().count(), 1);
    }
}
