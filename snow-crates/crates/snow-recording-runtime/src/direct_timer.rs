//! Keep short capture waits from rounding up to a coarse Windows tick.
use super::DirectRecordingConfig;

const PERIOD_MS: u32 = 1;

pub(super) trait TimerBackend {
    fn begin_period(&mut self, ms: u32) -> bool;
    fn end_period(&mut self, ms: u32);
}

#[cfg(windows)]
pub(super) struct WindowsTimer;

#[cfg(windows)]
impl TimerBackend for WindowsTimer {
    fn begin_period(&mut self, ms: u32) -> bool {
        use windows::Win32::Media::{TIMERR_NOERROR, timeBeginPeriod};
        // SAFETY: no pointers. RecordingTimer owns each successful request.
        unsafe { timeBeginPeriod(ms) == TIMERR_NOERROR }
    }

    fn end_period(&mut self, ms: u32) {
        // SAFETY: balance a successful request with the same period.
        unsafe { windows::Win32::Media::timeEndPeriod(ms) };
    }
}

enum Request {
    Idle,
    Acquired,
    // Avoid retrying on every wait. A later active interval can try again.
    Denied,
}

pub(super) struct RecordingTimer<B: TimerBackend> {
    backend: B,
    request: Request,
}

impl<B: TimerBackend> RecordingTimer<B> {
    pub(super) fn new(backend: B) -> Self {
        Self {
            backend,
            request: Request::Idle,
        }
    }

    pub(super) fn before_wait(
        &mut self,
        config: &DirectRecordingConfig,
        paused: bool,
        gpu_capture: bool,
    ) {
        if paused || !config.needs_precise_timer(gpu_capture) {
            self.release();
        } else if matches!(self.request, Request::Idle) {
            self.request = if self.backend.begin_period(PERIOD_MS) {
                Request::Acquired
            } else {
                Request::Denied
            };
        }
    }

    fn release(&mut self) {
        if matches!(self.request, Request::Acquired) {
            self.backend.end_period(PERIOD_MS);
        }
        self.request = Request::Idle;
    }
}

impl<B: TimerBackend> Drop for RecordingTimer<B> {
    fn drop(&mut self) {
        self.release();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::RecordingRegion;
    use Call::{Begin, End};
    use snow_recording_export::ExportFormat;
    use std::cell::{Cell, RefCell};

    #[derive(Debug, PartialEq, Eq)]
    enum Call {
        Begin(u32),
        End(u32),
    }

    #[derive(Default)]
    struct FakeTimer {
        calls: RefCell<Vec<Call>>,
        deny_next: Cell<bool>,
    }

    impl TimerBackend for &FakeTimer {
        fn begin_period(&mut self, ms: u32) -> bool {
            self.calls.borrow_mut().push(Begin(ms));
            !self.deny_next.replace(false)
        }

        fn end_period(&mut self, ms: u32) {
            self.calls.borrow_mut().push(End(ms));
        }
    }

    fn mp4(width: u32, height: u32) -> DirectRecordingConfig {
        DirectRecordingConfig {
            format: ExportFormat::Mp4,
            region: RecordingRegion::new(0, 0, width, height),
            capture_fps: 60,
            output_fps: 60,
            ..DirectRecordingConfig::audio_only("recording.mp4".into())
        }
    }

    #[test]
    fn pause_and_shutdown_each_release_one_active_request() {
        let config = mp4(1920, 1080);
        let backend = FakeTimer::default();
        let mut timer = RecordingTimer::new(&backend);
        timer.before_wait(&config, true, false);
        assert!(backend.calls.take().is_empty());

        timer.before_wait(&config, false, false);
        timer.before_wait(&config, false, false);
        assert_eq!(backend.calls.take(), [Begin(1)]);

        timer.before_wait(&config, true, false);
        timer.before_wait(&config, true, false);
        assert_eq!(backend.calls.take(), [End(1)]);

        timer.before_wait(&config, false, false);
        assert_eq!(backend.calls.take(), [Begin(1)]);
        drop(timer);
        assert_eq!(backend.calls.take(), [End(1)]);
    }

    #[test]
    fn gpu_fallback_releases_only_when_cpu_capture_no_longer_needs_precision() {
        for (config, on_fallback, on_drop) in [
            (mp4(3840, 2160), Some(End(1)), None),
            (
                DirectRecordingConfig {
                    maximum_width: Some(1920),
                    maximum_height: Some(1080),
                    ..mp4(3840, 2160)
                },
                None,
                Some(End(1)),
            ),
            (mp4(1920, 1080), None, Some(End(1))),
        ] {
            let backend = FakeTimer::default();
            let mut timer = RecordingTimer::new(&backend);
            timer.before_wait(&config, false, true);
            assert_eq!(backend.calls.take(), [Begin(1)]);

            timer.before_wait(&config, false, false);
            assert_eq!(backend.calls.take(), on_fallback.as_slice());
            timer.before_wait(&config, false, false);
            assert!(backend.calls.take().is_empty());
            drop(timer);
            assert_eq!(backend.calls.take(), on_drop.as_slice());
        }
    }

    #[test]
    fn denied_request_is_never_released_and_retries_only_after_resume() {
        let config = mp4(1920, 1080);
        let backend = FakeTimer::default();
        backend.deny_next.set(true);
        let mut timer = RecordingTimer::new(&backend);
        timer.before_wait(&config, false, true);
        timer.before_wait(&config, false, true);
        // This fallback still needs precision, so it must not retry.
        timer.before_wait(&config, false, false);
        timer.before_wait(&config, true, false);
        assert_eq!(backend.calls.take(), [Begin(1)]);

        timer.before_wait(&config, false, false);
        assert_eq!(backend.calls.take(), [Begin(1)]);
        drop(timer);
        assert_eq!(backend.calls.take(), [End(1)]);
    }

    #[test]
    fn shutdown_after_denial_has_no_period_to_release() {
        let backend = FakeTimer::default();
        backend.deny_next.set(true);
        let mut timer = RecordingTimer::new(&backend);
        timer.before_wait(&mp4(1920, 1080), false, false);
        drop(timer);
        assert_eq!(backend.calls.take(), [Begin(1)]);
    }
}
