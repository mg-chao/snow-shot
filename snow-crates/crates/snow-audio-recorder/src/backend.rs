use std::sync::Arc;
use std::time::{Duration, Instant};

use crate::device::{AudioDeviceInfo, DeviceFlow};
use crate::error::AudioResult;
use crate::packet::AudioEvent;
use crate::session::AudioStreamConfig;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AudioBackendKind {
    Auto,
    Wasapi,
    CoreAudio,
}

impl AudioBackendKind {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Auto => "auto",
            Self::Wasapi => "wasapi",
            Self::CoreAudio => "coreaudio-sck",
        }
    }
}

pub enum EngineEvent {
    Idle,
    Events(Vec<AudioEvent>),
}

pub trait AudioRecorderEngine: Send {
    fn poll(&mut self, timeout: Duration) -> AudioResult<EngineEvent>;

    /// Hand off remaining captured blocks on the worker thread. A block may straddle
    /// the stop instant; sinks clip it against their recording clock. Backends with
    /// native buffering should also flush partial packets here without reopening devices.
    fn drain_pending(&mut self, _stopped_at: Instant) -> Vec<AudioEvent> {
        let mut pending = Vec::new();
        // Custom engines may produce continuously, even on a nonblocking poll.
        for _ in 0..64 {
            match self.poll(Duration::ZERO) {
                Ok(EngineEvent::Events(events)) if !events.is_empty() => pending.extend(events),
                Ok(_) => break,
                Err(error) => {
                    pending.push(AudioEvent::Error(error));
                    break;
                }
            }
        }
        pending
    }

    /// Device readiness is independent of whether a silent device supplies PCM.
    fn source_states(&self) -> Option<[crate::AudioSourceStatus; 2]> {
        None
    }
}

/// Drain currently available input before each wait. Endpoints that reach the stop
/// boundary or fail are removed from the wait set while the others can still deliver.
#[cfg(any(windows, test))]
pub(crate) fn drain_capture_sources<H: Copy + Default>(
    mut endpoints: [Option<H>; 2],
    deadline: Instant,
    cancellation: &snow_core::cancellation::CancellationToken,
    mut finished: impl FnMut(crate::AudioSourceKind) -> bool,
    mut wait: impl FnMut(&[H], Duration) -> AudioResult<()>,
) -> AudioResult<()> {
    use crate::AudioSourceKind::{Microphone, System};

    while !cancellation.is_canceled() {
        let mut pending = [H::default(); 2];
        let mut count = 0;
        for (source, endpoint) in [System, Microphone].into_iter().zip(&mut endpoints) {
            if let Some(handle) = *endpoint {
                if finished(source) {
                    *endpoint = None;
                } else {
                    pending[count] = handle;
                    count += 1;
                }
            }
        }
        let remaining = deadline.saturating_duration_since(Instant::now());
        if count == 0 || remaining.is_zero() || cancellation.is_canceled() {
            break;
        }
        // The endpoint event has no connection to the Rust cancellation token.
        wait(&pending[..count], remaining.min(Duration::from_millis(25)))?;
    }
    Ok(())
}

/// Keep an optional endpoint's shutdown failure local while another source is healthy.
#[cfg(any(windows, target_os = "macos", test))]
pub(crate) fn record_drain_error(
    states: &mut [crate::AudioSourceStatus; 2],
    source: crate::AudioSourceKind,
    required: bool,
    error: crate::AudioError,
    events: &mut Vec<AudioEvent>,
) {
    use crate::AudioSourceStatus::*;
    states[crate::control::source_index(source)] = match error {
        crate::AudioError::AccessDenied => PermissionDenied,
        crate::AudioError::Canceled => Stopped,
        _ => Unavailable,
    };
    if required || !states.contains(&Ready) {
        events.push(AudioEvent::Error(error));
    }
}

pub trait AudioBackend: Send + Sync {
    fn enumerate_devices(&self, flow: DeviceFlow) -> AudioResult<Vec<AudioDeviceInfo>>;
    fn create_engine(&self, config: AudioStreamConfig)
    -> AudioResult<Box<dyn AudioRecorderEngine>>;

    /// Publish source-specific initialization failures even when no engine starts.
    /// Backends that do not report startup state retain the existing creation path.
    fn create_engine_with_controls(
        &self,
        config: AudioStreamConfig,
        _control: &crate::AudioControlHandle,
    ) -> AudioResult<Box<dyn AudioRecorderEngine>> {
        self.create_engine(config)
    }
}

pub fn backend_for_kind(kind: AudioBackendKind) -> AudioResult<Arc<dyn AudioBackend>> {
    crate::platform::build_backend(kind)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{AudioError, AudioSourceKind::*, AudioSourceStatus::*};

    #[test]
    fn final_drain_retries_an_empty_endpoint_when_its_last_packet_arrives() {
        use std::cell::Cell;

        let waits = Cell::new(0);
        let mut reads = Vec::new();
        drain_capture_sources(
            [Some(1), Some(2)],
            Instant::now() + Duration::from_secs(60),
            &Default::default(),
            |source| {
                reads.push(source);
                source == System || waits.get() == 1
            },
            |handles, timeout| {
                assert_eq!(handles, [2]);
                assert!(!timeout.is_zero() && timeout <= Duration::from_millis(25));
                assert_eq!(waits.replace(waits.get() + 1), 0);
                Ok(())
            },
        )
        .unwrap();
        assert_eq!(reads, [System, Microphone, Microphone]);
        assert_eq!(waits.get(), 1);
    }

    #[test]
    fn final_drain_reads_buffered_input_even_after_its_deadline() {
        let mut reads = 0;
        drain_capture_sources(
            [None, Some(2)],
            Instant::now(),
            &Default::default(),
            |source| {
                assert_eq!(source, Microphone);
                reads += 1;
                false
            },
            |_, _| panic!("waited past the stop deadline"),
        )
        .unwrap();
        assert_eq!(reads, 1);
    }

    #[test]
    fn final_drain_reports_optional_failure_when_the_last_source_is_lost() {
        let mut states = [Ready, Ready];
        let mut events = Vec::new();
        record_drain_error(
            &mut states,
            Microphone,
            false,
            AudioError::AccessDenied,
            &mut events,
        );
        assert_eq!(states, [Ready, PermissionDenied]);
        assert!(events.is_empty());
        record_drain_error(
            &mut states,
            System,
            false,
            AudioError::DeviceLost,
            &mut events,
        );
        assert_eq!(states, [Unavailable, PermissionDenied]);
        assert!(matches!(
            events.as_slice(),
            [AudioEvent::Error(AudioError::DeviceLost)]
        ));
    }
}
