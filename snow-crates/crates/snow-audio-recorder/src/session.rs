use std::sync::{Arc, OnceLock};
use std::time::{Duration, Instant};

use crate::backend::{self, AudioBackend, AudioBackendKind};
use crate::device::{AudioDeviceInfo, DeviceFlow, DeviceSelector};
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
    pub device: DeviceSelector,
    startup_fallback: Option<DeviceSelector>,
    pub output_format: AudioFormat,
    pub packet_duration: Duration,
}

impl SourceConfig {
    fn with_defaults(device: DeviceSelector, channels: u16) -> Self {
        Self {
            enabled: true,
            required: true,
            device,
            startup_fallback: None,
            output_format: AudioFormat::new(48_000, channels),
            packet_duration: Duration::from_millis(10),
        }
    }

    pub fn default_system() -> Self {
        Self::with_defaults(DeviceSelector::DefaultRender, 2)
    }

    pub fn default_microphone() -> Self {
        Self::with_defaults(DeviceSelector::DefaultCapture, 1)
    }

    pub(crate) fn prefer_microphone(&mut self, id: Option<&str>) {
        if let Some(id) = id.filter(|id| !id.is_empty()) {
            self.device = DeviceSelector::Id(id.to_owned());
            self.startup_fallback = Some(DeviceSelector::DefaultCapture);
        } else {
            self.device = DeviceSelector::DefaultCapture;
            self.startup_fallback = None;
        }
    }

    /// Only the first open may switch to the default. Recovery retries the resolved device.
    #[cfg(any(windows, target_os = "macos", test))]
    fn open_initial<T>(
        &mut self,
        cancellation: &CancellationToken,
        mut start: impl FnMut(&Self) -> AudioResult<T>,
    ) -> AudioResult<T> {
        let mut open = |source: &Self| {
            if cancellation.is_canceled() {
                Err(AudioError::Canceled)
            } else {
                start(source)
            }
        };
        match (open(self), self.startup_fallback.take()) {
            (Err(AudioError::DeviceUnavailable(_) | AudioError::DeviceLost), Some(default)) => {
                self.device = default;
                open(self)
            }
            (result, _) => result,
        }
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

/// Classify the native result before optional-source errors are suppressed. The
/// publication is short and ordered against cancellation; native creation never
/// runs while holding the token's publication lock.
#[cfg(any(windows, target_os = "macos", test))]
pub(crate) fn start_source<T>(
    source: AudioSourceKind,
    config: &mut SourceConfig,
    cancellation: &CancellationToken,
    control: &AudioControlHandle,
    status: &mut AudioSourceStatus,
    start: impl FnMut(&SourceConfig) -> AudioResult<T>,
) -> AudioResult<Option<T>> {
    let opened = if config.enabled {
        config.open_initial(cancellation, start).map(Some)
    } else {
        Ok(None)
    };
    let result = match opened {
        Ok(stream) => {
            *status = if stream.is_some() {
                AudioSourceStatus::Ready
            } else {
                AudioSourceStatus::Disabled
            };
            Ok(stream)
        }
        Err(error) => {
            *status = match error {
                AudioError::AccessDenied => AudioSourceStatus::PermissionDenied,
                AudioError::Canceled => AudioSourceStatus::Stopped,
                _ => AudioSourceStatus::Unavailable,
            };
            if config.required || matches!(error, AudioError::Canceled) {
                Err(error)
            } else {
                Ok(None)
            }
        }
    };
    if cancellation
        .commit(|| control.set_source_status(source, *status))
        .is_err()
    {
        *status = AudioSourceStatus::Stopped;
        return Err(AudioError::Canceled);
    }
    result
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
        if microphone {
            config.microphone.prefer_microphone(microphone_id);
        }
        config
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

    fn open_microphone(
        config: &mut AudioStreamConfig,
        control: &AudioControlHandle,
        open: impl FnMut(&SourceConfig) -> AudioResult<()>,
    ) -> AudioResult<Option<()>> {
        start_source(
            AudioSourceKind::Microphone,
            &mut config.microphone,
            &config.cancellation,
            control,
            &mut AudioSourceStatus::Starting,
            open,
        )
    }

    #[test]
    fn microphone_preference_only_falls_back_during_initial_open() {
        let saved =
            AudioStreamConfig::for_sources(false, true, Some("headset"), Default::default());
        let headset = DeviceSelector::Id("headset".into());
        let control = AudioControlHandle::new();
        control.initialize_sources(false, true);
        let mut first = saved.clone();
        let mut attempts = Vec::new();
        open_microphone(&mut first, &control, |config| {
            attempts.push(config.device.clone());
            assert_eq!(
                control.source_status(AudioSourceKind::Microphone),
                AudioSourceStatus::Starting
            );
            if config.device == headset {
                Err(AudioError::DeviceLost)
            } else {
                Ok(())
            }
        })
        .unwrap();
        assert_eq!(attempts, [headset.clone(), DeviceSelector::DefaultCapture]);
        assert_eq!(first.microphone.device, DeviceSelector::DefaultCapture);
        assert_eq!(
            control.source_status(AudioSourceKind::Microphone),
            AudioSourceStatus::Ready
        );

        let mut next = saved;
        open_microphone(&mut next, &control, |config| {
            assert_eq!(config.device, headset);
            Ok(())
        })
        .unwrap();
        let mut attempts = 0;
        let result = open_microphone(&mut next, &control, |_| {
            attempts += 1;
            Err(AudioError::DeviceLost)
        });
        assert!(matches!(result, Err(AudioError::DeviceLost)));
        assert_eq!(attempts, 1);
        assert_eq!(next.microphone.device, headset);
    }

    #[test]
    fn microphone_retry_keeps_the_default_after_both_startup_opens_fail() {
        let mut config =
            AudioStreamConfig::for_sources(false, true, Some("headset"), Default::default());
        let control = AudioControlHandle::new();
        control.initialize_sources(false, true);
        let mut attempts = Vec::new();
        let result = open_microphone(&mut config, &control, |source| {
            attempts.push(source.device.clone());
            Err(AudioError::DeviceLost)
        });
        assert!(matches!(result, Err(AudioError::DeviceLost)));
        assert_eq!(
            control.source_status(AudioSourceKind::Microphone),
            AudioSourceStatus::Unavailable
        );

        open_microphone(&mut config, &control, |source| {
            attempts.push(source.device.clone());
            Ok(())
        })
        .unwrap();
        assert_eq!(
            attempts,
            [
                DeviceSelector::Id("headset".into()),
                DeviceSelector::DefaultCapture,
                DeviceSelector::DefaultCapture,
            ]
        );
        assert_eq!(
            control.source_status(AudioSourceKind::Microphone),
            AudioSourceStatus::Ready
        );
    }

    #[test]
    fn microphone_fallback_is_bounded_and_respects_denial_and_cancellation() {
        let control = AudioControlHandle::new();
        for (failure, expected, status) in [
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
            let mut config =
                AudioStreamConfig::for_sources(false, true, Some("mic"), Default::default());
            let mut attempts = 0;
            let result = open_microphone(&mut config, &control, |_| {
                attempts += 1;
                Err(failure.clone())
            });
            assert!(result.is_err());
            assert_eq!(attempts, expected);
            assert_eq!(control.source_status(AudioSourceKind::Microphone), status);
        }
        control.initialize_sources(false, true);
        let cancellation = CancellationToken::default();
        let mut config =
            AudioStreamConfig::for_sources(false, true, Some("mic"), cancellation.clone());
        let result = open_microphone(&mut config, &control, |source| {
            assert!(!source.device.is_default());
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
