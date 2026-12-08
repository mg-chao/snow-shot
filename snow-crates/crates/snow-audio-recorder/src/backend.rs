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

#[cfg(any(windows, target_os = "macos", test))]
pub(crate) enum DrainProgress {
    Finished,
    Pending,
    Read,
}

/// Service each endpoint before waiting. Give remaining endpoints one last
/// nonblocking pass over buffered input at the deadline.
#[cfg(any(windows, target_os = "macos", test))]
pub(crate) fn drain_capture_sources<H: Copy + Default>(
    mut endpoints: [Option<H>; 2],
    deadline: Instant,
    cancellation: &snow_core::cancellation::CancellationToken,
    mut read: impl FnMut(crate::AudioSourceKind, bool) -> DrainProgress,
    mut wait: impl FnMut(&[H], Duration) -> AudioResult<()>,
) -> AudioResult<()> {
    use crate::AudioSourceKind::{Microphone, System};

    while !cancellation.is_canceled() {
        let final_pass = Instant::now() >= deadline;
        let mut pending = [H::default(); 2];
        let mut count = 0;
        let mut read_any = false;
        for (source, endpoint) in [System, Microphone].into_iter().zip(&mut endpoints) {
            if let Some(handle) = *endpoint {
                match read(source, final_pass) {
                    DrainProgress::Finished => *endpoint = None,
                    progress => {
                        read_any |= matches!(progress, DrainProgress::Read);
                        pending[count] = handle;
                        count += 1;
                    }
                }
            }
        }
        if final_pass || count == 0 || cancellation.is_canceled() {
            break;
        }
        let remaining = deadline.saturating_duration_since(Instant::now());
        if !read_any && !remaining.is_zero() {
            // Native endpoint events have no connection to the Rust cancellation token.
            wait(&pending[..count], remaining.min(Duration::from_millis(25)))?;
        }
    }
    Ok(())
}

/// Keep optional shutdown failures in source status so the recording can finish.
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
    if required {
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
            |source, final_pass| {
                assert!(!final_pass);
                reads.push(source);
                if source == System || waits.get() == 1 {
                    DrainProgress::Finished
                } else {
                    DrainProgress::Pending
                }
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
            |source, final_pass| {
                assert!(final_pass);
                assert_eq!(source, Microphone);
                reads += 1;
                DrainProgress::Pending
            },
            |_, _| panic!("waited past the stop deadline"),
        )
        .unwrap();
        assert_eq!(reads, 1);
    }

    #[test]
    fn final_drain_preserves_optional_failure_status_without_a_fatal_event() {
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
        assert!(events.is_empty());
        record_drain_error(
            &mut states,
            Microphone,
            true,
            AudioError::DeviceLost,
            &mut events,
        );
        assert_eq!(states, [Unavailable, Unavailable]);
        assert!(matches!(
            events.as_slice(),
            [AudioEvent::Error(AudioError::DeviceLost)]
        ));
    }

    #[test]
    fn final_drain_services_a_burst_of_microphone_callbacks_before_waiting_again() {
        use std::cell::{Cell, RefCell};
        use std::collections::VecDeque;

        let queued = RefCell::new(VecDeque::new());
        let waits = Cell::new(0);
        let mut received = Vec::new();
        drain_capture_sources(
            [Some(()), Some(())],
            Instant::now() + Duration::from_secs(60),
            &Default::default(),
            |source, final_pass| {
                assert!(!final_pass);
                if source == System {
                    return DrainProgress::Pending;
                }
                let Some(buffer) = queued.borrow_mut().pop_front() else {
                    return DrainProgress::Pending;
                };
                received.push(buffer);
                if buffer == 10 {
                    DrainProgress::Finished
                } else {
                    DrainProgress::Read
                }
            },
            |handles, _| {
                let pass = waits.get();
                waits.set(pass + 1);
                match pass {
                    0 => {
                        assert_eq!(handles.len(), 2);
                        queued.borrow_mut().extend(1..=8);
                    }
                    1 => {
                        assert_eq!(handles.len(), 2);
                        assert!(queued.borrow().is_empty());
                        queued.borrow_mut().extend(9..=10);
                    }
                    2 => {
                        assert_eq!(handles.len(), 1);
                        return Err(AudioError::Canceled);
                    }
                    _ => panic!("waited after the scripted stop"),
                }
                Ok(())
            },
        )
        .unwrap_err();
        assert_eq!(received, (1..=10).collect::<Vec<_>>());
    }
}
