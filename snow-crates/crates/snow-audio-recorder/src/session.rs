use std::sync::{Arc, OnceLock};
use std::time::{Duration, Instant};

use crate::backend::{self, AudioBackend, AudioBackendKind};
use crate::device::{AudioDeviceInfo, DeviceFlow, MicrophoneSelection};
use crate::error::AudioResult;
use crate::format::AudioFormat;
use crate::streaming::AudioStreamHandle;
#[cfg(any(windows, target_os = "macos", test))]
use crate::{AudioControlHandle, AudioError, AudioSourceKind, AudioSourceStatus};
use snow_core::cancellation::CancellationToken;

#[derive(Clone, Debug)]
pub struct SourceConfig {
    pub enabled: bool,
    pub required: bool,
    pub output_format: AudioFormat,
    pub packet_duration: Duration,
}

impl SourceConfig {
    fn with_defaults(channels: u16) -> Self {
        Self {
            enabled: true,
            required: true,
            output_format: AudioFormat::new(48_000, channels),
            packet_duration: Duration::from_millis(10),
        }
    }

    pub fn default_system() -> Self {
        Self::with_defaults(2)
    }

    pub fn default_microphone() -> Self {
        Self::with_defaults(1)
    }

    pub fn validate(&self) -> AudioResult<()> {
        if !self.enabled {
            return Ok(());
        }

        self.output_format.validate()?;
        if self.packet_duration.is_zero() {
            return Err(crate::error::AudioError::InvalidConfig(
                "packet duration must be greater than zero".into(),
            ));
        }
        Ok(())
    }
}

/// The engine keeps this result for recovery. An absent ID follows the system
/// default, including after an unsuccessful optional fallback attempt.
#[cfg(any(windows, target_os = "macos", test))]
#[derive(Debug)]
pub(crate) struct StartedSource<T> {
    pub stream: Option<T>,
    pub device_id: Option<String>,
    pub status: AudioSourceStatus,
}

#[derive(Clone, Debug)]
pub struct RestartPolicy {
    pub auto_rebind_on_default_change: bool,
    pub max_attempts: u32,
    pub initial_backoff: Duration,
    pub max_backoff: Duration,
}

impl Default for RestartPolicy {
    fn default() -> Self {
        Self {
            auto_rebind_on_default_change: true,
            max_attempts: 8,
            initial_backoff: Duration::from_millis(100),
            max_backoff: Duration::from_secs(2),
        }
    }
}

#[derive(Clone, Debug)]
pub struct AudioStreamConfig {
    /// Controller-accepted stop, visible even while the consumer is busy finalizing video.
    pub recording_stop: Option<Arc<OnceLock<Instant>>>,
    pub cancellation: CancellationToken,
    pub system: SourceConfig,
    pub microphone: SourceConfig,
    pub microphone_selection: MicrophoneSelection,
    pub event_buffer_depth: usize,
    pub max_consecutive_errors: usize,
    pub restart_policy: RestartPolicy,
}

impl Default for AudioStreamConfig {
    fn default() -> Self {
        Self {
            recording_stop: None,
            cancellation: Default::default(),
            system: SourceConfig::default_system(),
            microphone: SourceConfig::default_microphone(),
            microphone_selection: MicrophoneSelection::Default,
            event_buffer_depth: 128,
            max_consecutive_errors: 30,
            restart_policy: RestartPolicy::default(),
        }
    }
}

impl AudioStreamConfig {
    /// Both recording and preview honor a saved input only when the microphone is enabled.
    pub fn for_sources(
        system: bool,
        microphone: bool,
        microphone_id: Option<&str>,
        cancellation: CancellationToken,
    ) -> Self {
        let mut config = Self {
            cancellation,
            ..Self::default()
        };
        config.system.enabled = system;
        config.microphone.enabled = microphone;
        if microphone && let Some(id) = microphone_id.filter(|id| !id.is_empty()) {
            config.microphone_selection = MicrophoneSelection::Preferred(id.to_owned());
        }
        config
    }

    #[cfg(any(windows, target_os = "macos", test))]
    pub(crate) fn start_source<T>(
        &self,
        source: AudioSourceKind,
        control: &AudioControlHandle,
        mut start: impl FnMut(Option<&str>) -> AudioResult<T>,
    ) -> AudioResult<StartedSource<T>> {
        let config = match source {
            AudioSourceKind::System => &self.system,
            AudioSourceKind::Microphone => &self.microphone,
        };
        let mut device_id = match (source, &self.microphone_selection) {
            (AudioSourceKind::Microphone, MicrophoneSelection::Preferred(id)) if config.enabled => {
                Some(id.as_str())
            }
            _ => None,
        };
        let mut open = |id| {
            if self.cancellation.is_canceled() {
                Err(AudioError::Canceled)
            } else {
                start(id)
            }
        };
        let opened = if config.enabled {
            match open(device_id) {
                Err(AudioError::DeviceUnavailable(_) | AudioError::DeviceLost)
                    if device_id.is_some() =>
                {
                    device_id = None;
                    open(None)
                }
                result => result,
            }
            .map(Some)
        } else {
            Ok(None)
        };
        let status = match &opened {
            Ok(Some(_)) => AudioSourceStatus::Ready,
            Ok(None) => AudioSourceStatus::Disabled,
            Err(AudioError::AccessDenied) => AudioSourceStatus::PermissionDenied,
            Err(AudioError::Canceled) => AudioSourceStatus::Stopped,
            Err(_) => AudioSourceStatus::Unavailable,
        };
        // Publish only the final outcome. Never hold the cancellation lock during native creation.
        self.cancellation
            .commit(|| control.set_source_status(source, status))
            .map_err(|_| AudioError::Canceled)?;
        let stream = match opened {
            Ok(stream) => stream,
            Err(AudioError::Canceled) => return Err(AudioError::Canceled),
            Err(_) if !config.required => None,
            // WASAPI initializes on first poll. Reporting a transient device loss
            // here would cause the stream loop to repeat the entire startup policy.
            Err(AudioError::DeviceLost) => {
                return Err(AudioError::DeviceUnavailable(
                    AudioError::DeviceLost.to_string(),
                ));
            }
            Err(error) => return Err(error),
        };
        Ok(StartedSource {
            stream,
            device_id: device_id.map(str::to_owned),
            status,
        })
    }

    pub fn validate(&self) -> AudioResult<()> {
        if self.cancellation.is_canceled() {
            return Err(crate::error::AudioError::Canceled);
        }
        self.system.validate()?;
        self.microphone.validate()?;

        if !self.system.enabled && !self.microphone.enabled {
            return Err(crate::error::AudioError::InvalidConfig(
                "at least one audio source must be enabled".into(),
            ));
        }

        if self.event_buffer_depth == 0 {
            return Err(crate::error::AudioError::InvalidConfig(
                "event buffer depth must be greater than zero".into(),
            ));
        }

        if self.max_consecutive_errors == 0 {
            return Err(crate::error::AudioError::InvalidConfig(
                "max_consecutive_errors must be greater than zero".into(),
            ));
        }

        if self.restart_policy.max_attempts == 0 {
            return Err(crate::error::AudioError::InvalidConfig(
                "restart policy max_attempts must be greater than zero".into(),
            ));
        }

        if self.restart_policy.initial_backoff.is_zero()
            || self.restart_policy.max_backoff.is_zero()
        {
            return Err(crate::error::AudioError::InvalidConfig(
                "restart backoff durations must be greater than zero".into(),
            ));
        }

        if self.restart_policy.initial_backoff > self.restart_policy.max_backoff {
            return Err(crate::error::AudioError::InvalidConfig(
                "restart initial_backoff must be <= max_backoff".into(),
            ));
        }

        Ok(())
    }
}

pub struct AudioSessionBuilder {
    backend_override: Option<Arc<dyn AudioBackend>>,
    backend_kind: AudioBackendKind,
}

impl AudioSessionBuilder {
    pub fn new() -> Self {
        Self {
            backend_override: None,
            backend_kind: AudioBackendKind::Auto,
        }
    }

    pub fn with_backend(mut self, backend: Arc<dyn AudioBackend>) -> Self {
        self.backend_override = Some(backend);
        self
    }

    pub fn with_backend_kind(mut self, kind: AudioBackendKind) -> Self {
        self.backend_kind = kind;
        self.backend_override = None;
        self
    }

    pub fn build(self) -> AudioResult<AudioSession> {
        let backend = if let Some(backend) = self.backend_override {
            backend
        } else {
            backend::backend_for_kind(self.backend_kind)?
        };

        Ok(AudioSession { backend })
    }
}

impl Default for AudioSessionBuilder {
    fn default() -> Self {
        Self::new()
    }
}

pub struct AudioSession {
    backend: Arc<dyn AudioBackend>,
}

impl AudioSession {
    pub fn builder() -> AudioSessionBuilder {
        AudioSessionBuilder::new()
    }

    pub fn new() -> AudioResult<Self> {
        Self::builder().build()
    }

    pub fn enumerate_render_devices(&self) -> AudioResult<Vec<AudioDeviceInfo>> {
        self.backend.enumerate_devices(DeviceFlow::Render)
    }

    pub fn enumerate_capture_devices(&self) -> AudioResult<Vec<AudioDeviceInfo>> {
        self.backend.enumerate_devices(DeviceFlow::Capture)
    }

    pub fn start_streaming(&self, config: AudioStreamConfig) -> AudioResult<AudioStreamHandle> {
        self.start_streaming_with_controls(config, crate::AudioControlHandle::new())
    }

    pub fn start_streaming_with_controls(
        &self,
        config: AudioStreamConfig,
        control: crate::AudioControlHandle,
    ) -> AudioResult<AudioStreamHandle> {
        config.validate()?;
        if config
            .cancellation
            .commit(|| control.initialize_sources(config.system.enabled, config.microphone.enabled))
            .is_err()
        {
            control.mark_stopped();
            return Err(crate::AudioError::Canceled);
        }
        let engine = self
            .backend
            .create_engine(config.clone(), &control)
            .inspect_err(|error| {
                let _ = config
                    .cancellation
                    .commit(|| control.mark_initialization_error(error));
                if config.cancellation.is_canceled() {
                    control.mark_stopped();
                }
            })?;
        AudioStreamHandle::start(engine, config, control)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{AudioControlHandle, AudioError, AudioSourceKind, AudioSourceStatus};

    #[test]
    fn microphone_preference_only_falls_back_during_initial_open() {
        let request =
            AudioStreamConfig::for_sources(false, true, Some("headset"), Default::default());
        let control = AudioControlHandle::new();
        control.initialize_sources(false, true);
        let mut attempts = Vec::new();
        let first = request
            .start_source(AudioSourceKind::Microphone, &control, |id| {
                attempts.push(id.map(str::to_owned));
                assert_eq!(
                    control.source_status(AudioSourceKind::Microphone),
                    AudioSourceStatus::Starting
                );
                if id.is_some() {
                    Err(AudioError::DeviceLost)
                } else {
                    Ok(())
                }
            })
            .unwrap();
        assert_eq!(attempts, [Some("headset".to_owned()), None]);
        assert_eq!(first.device_id, None);
        assert_eq!(first.stream, Some(()));
        assert_eq!(first.status, AudioSourceStatus::Ready);
        // Reusing the same request for a new recording must try the headset again.
        let next = request
            .start_source(AudioSourceKind::Microphone, &control, |id| {
                assert_eq!(id, Some("headset"));
                Ok(())
            })
            .unwrap();
        assert_eq!(next.device_id.as_deref(), Some("headset"));
    }

    #[test]
    fn microphone_retry_keeps_the_default_after_both_startup_opens_fail() {
        let mut request =
            AudioStreamConfig::for_sources(false, true, Some("headset"), Default::default());
        request.microphone.required = false;
        let control = AudioControlHandle::new();
        let mut attempts = Vec::new();
        let resolved = request
            .start_source::<()>(AudioSourceKind::Microphone, &control, |id| {
                attempts.push(id.map(str::to_owned));
                Err(AudioError::DeviceLost)
            })
            .unwrap();
        assert_eq!(attempts, [Some("headset".to_owned()), None]);
        assert_eq!(resolved.status, AudioSourceStatus::Unavailable);
        assert_eq!(resolved.device_id, None);
        assert!(resolved.stream.is_none());
    }

    #[test]
    fn microphone_selection_never_redirects_system_audio() {
        let request =
            AudioStreamConfig::for_sources(true, true, Some("headset"), Default::default());
        let system = request
            .start_source(AudioSourceKind::System, &AudioControlHandle::new(), |id| {
                assert!(id.is_none());
                Ok(())
            })
            .unwrap();
        assert!(system.device_id.is_none());
    }

    #[test]
    fn microphone_fallback_is_bounded_and_respects_denial_and_cancellation() {
        let control = AudioControlHandle::new();
        for (failure, expected, status) in [
            (AudioError::DeviceLost, 2, AudioSourceStatus::Unavailable),
            (
                AudioError::DeviceUnavailable("busy".into()),
                2,
                AudioSourceStatus::Unavailable,
            ),
            (
                AudioError::AccessDenied,
                1,
                AudioSourceStatus::PermissionDenied,
            ),
            (AudioError::Canceled, 1, AudioSourceStatus::Stopped),
        ] {
            let config =
                AudioStreamConfig::for_sources(false, true, Some("mic"), Default::default());
            let mut attempts = 0;
            let result = config.start_source::<()>(AudioSourceKind::Microphone, &control, |_| {
                attempts += 1;
                Err(failure.clone())
            });
            assert!(!result.unwrap_err().is_retryable());
            assert_eq!(attempts, expected);
            assert_eq!(control.source_status(AudioSourceKind::Microphone), status);
        }
        control.initialize_sources(false, true);
        let cancellation = CancellationToken::default();
        let config = AudioStreamConfig::for_sources(false, true, Some("mic"), cancellation.clone());
        let result = config.start_source::<()>(AudioSourceKind::Microphone, &control, |id| {
            assert_eq!(id, Some("mic"));
            cancellation.cancel();
            Err(AudioError::DeviceLost)
        });
        assert!(matches!(result, Err(AudioError::Canceled)));
        assert_eq!(
            control.source_status(AudioSourceKind::Microphone),
            AudioSourceStatus::Starting
        );
    }

    #[test]
    fn all_optional_startup_failures_keep_individual_source_statuses() {
        struct FailedBackend;
        impl AudioBackend for FailedBackend {
            fn enumerate_devices(&self, _: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>> {
                Ok(Vec::new())
            }
            fn create_engine(
                &self,
                config: AudioStreamConfig,
                control: &AudioControlHandle,
            ) -> AudioResult<Box<dyn crate::backend::AudioRecorderEngine>> {
                assert!(!config.system.required && !config.microphone.required);
                config
                    .cancellation
                    .commit(|| {
                        control.set_source_status(
                            AudioSourceKind::System,
                            AudioSourceStatus::Unavailable,
                        );
                        control.set_source_status(
                            AudioSourceKind::Microphone,
                            AudioSourceStatus::PermissionDenied,
                        );
                    })
                    .unwrap();
                Err(AudioError::DeviceUnavailable("no sources".into()))
            }
        }
        let session = AudioSession::builder()
            .with_backend(Arc::new(FailedBackend))
            .build()
            .unwrap();
        let control = AudioControlHandle::new();
        let mut config = AudioStreamConfig::default();
        config.system.required = false;
        config.microphone.required = false;
        assert!(matches!(
            session.start_streaming_with_controls(config, control.clone()),
            Err(AudioError::DeviceUnavailable(_))
        ));
        let levels = control.take_levels();
        assert_eq!(levels.system.status, AudioSourceStatus::Unavailable);
        assert_eq!(
            levels.microphone.status,
            AudioSourceStatus::PermissionDenied
        );
    }

    #[test]
    fn successful_stream_keeps_classified_optional_source_failure() {
        struct SilentEngine;
        impl crate::backend::AudioRecorderEngine for SilentEngine {
            fn poll(&mut self, _: Duration) -> AudioResult<crate::backend::EngineEvent> {
                std::thread::sleep(Duration::from_millis(1));
                Ok(crate::backend::EngineEvent::Idle)
            }
        }
        struct PartialBackend;
        impl AudioBackend for PartialBackend {
            fn enumerate_devices(&self, _: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>> {
                Ok(Vec::new())
            }
            fn create_engine(
                &self,
                config: AudioStreamConfig,
                control: &AudioControlHandle,
            ) -> AudioResult<Box<dyn crate::backend::AudioRecorderEngine>> {
                config
                    .cancellation
                    .commit(|| {
                        control
                            .set_source_status(AudioSourceKind::System, AudioSourceStatus::Ready);
                        control.set_source_status(
                            AudioSourceKind::Microphone,
                            AudioSourceStatus::PermissionDenied,
                        );
                    })
                    .unwrap();
                Ok(Box::new(SilentEngine))
            }
        }
        let session = AudioSession::builder()
            .with_backend(Arc::new(PartialBackend))
            .build()
            .unwrap();
        let control = AudioControlHandle::new();
        let stream = session
            .start_streaming_with_controls(AudioStreamConfig::default(), control.clone())
            .unwrap();
        let levels = control.take_levels();
        assert_eq!(levels.system.status, AudioSourceStatus::Ready);
        assert_eq!(
            levels.microphone.status,
            AudioSourceStatus::PermissionDenied
        );
        drop(stream);
    }
}
